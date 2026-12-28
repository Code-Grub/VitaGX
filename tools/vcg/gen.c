/*
 * gen.c - vcg code generation: AST to gxptool short form.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * 1. Evaluate. The entry function runs at compile time over values whose
 *    components are either constants or references to one channel of a
 *    "base": an input varying, a texel fetched before the program runs, a
 *    uniform, a literal or a temporary. Swizzles, constructors and swizzled
 *    writes only move references around, so they cost no instructions.
 *    Arithmetic appends an op (mul, add, min, max) to a straight-line list.
 *    Helper functions are inlined.
 * 2. Remove dead ops and fuse a mul feeding one add into mad.
 * 3. Legalise each op for the USSE operand rules gxptool enforces (see
 *    tools/gxptool/README.md and docs/testing.md, hardware run 1):
 *    - mul/add/min/max (f32): src1 reads 4 channels from any bank with a
 *      free swizzle (xyzw, 0, 1, 2, half); src2 must be an internal register
 *      (i0-i3) with a swizzle from the 16-entry table, because a src2 that
 *      is not iN only has .x and .y on hardware. vcg also uses c0.xxxx (0.0,
 *      the built-in constant table) as a src2.
 *    - mad: dest = iA * src1 + iC, every source from the 32-entry table.
 *    - moves into iN use pack.f32.f32, as Sony's compiler does.
 *    Values that do not fit are moved into a fresh temporary first.
 * 4. Keep every temporary in i0-i3 (linear scan; error past four live).
 * 5. Print the .gxs: declarations, then phas and the instructions.
 * Choices that copy what Sony's compiler does in the sample shaders are
 * marked "Sony" below; the rest are vcg's own and listed in README.md.
 */
#include "vcg.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../gxptool/mem.h"

/* Room for a shader: values, operations and conditions. Few need more, and it
 * takes 3 MB, so only a shader that did not fit is compiled again with
 * more. */
#define SOMEB 1200
#define SOMEOPS 1536
#define SOMEC 1024
#define MOREB 6000
#define MOREOPS 8000
#define MOREC 6000
#define MAXVARS 256

typedef struct {
	int base; /* < 0: constant k (a bool: the condition cn) */
	int ch;
	float k;
	int cn; /* bool values (val.ty TY_BOOL): condition handle, see "conditions" */
} comp;

typedef struct {
	int n;  /* components; 0 for a sampler */
	int ty; /* TY_FLOAT (half and fixed are computed as float), TY_BOOL, TY_SAMPLER2D */
	comp c[4];
	int sampler;
	int mat1; /* a matrix or array uniform: its base + 1 (0 = neither) */
	int agg;  /* a struct, matrix or array built in the shader: G.ag index + 1 */
	int isint; /* holds a whole number (int variables, 7, floor() of an int) */
} val;

/* A value made of values. They are never changed once built, so copying a
 * struct is copying its number: writing to a member builds a new one. */
enum { A_STRUCT, A_MATRIX, A_ARRAY };
typedef struct {
	int kind, sidx, n; /* struct index; members, rows or elements */
	val *m;
} agg;

/* B_SPILL: a temporary kept in r registers (when i0-i2 run out, or when it
 * lives across a texture read); B_DTEX: a texel read in the code with
 * smp2d, also in r registers; B_PAKEEP: the color of a program that
 * discards, kept in PA scratch (`.pa_scratch`) for phase 2, as Sony keeps
 * it in PA. All three are read like PA inputs. */
enum { B_INPUT, B_TEXEL, B_UNIFORM, B_LITERAL, B_TEMP, B_SPILL, B_DTEX, B_PAKEEP };

/* ---- conditions (milestone 4) ----
 * A bool is a condition built at compile time: a constant, a leaf "d OP 0"
 * (or "d OP 0.5") on one scalar channel d, or AND/OR of two conditions.
 * Negation is pushed down to the leaves when it is built, so the tree has no
 * NOT. a < b becomes the leaf (a - b) < 0, which is what Sony's
 * tst.sub.f32 tests: the ALU result's sign and zero flags. */
enum { C_CONST, C_LEAF, C_AND, C_OR };
/* comparison codes; c ^ 1 is the negation */
enum { CMP_LT, CMP_GE, CMP_GT, CMP_LE, CMP_EQ, CMP_NE };
#define C_FALSE 0
#define C_TRUE 1

typedef struct {
	int kind, n;
	char name[64]; /* name used in the short-form code */
	char decl[64]; /* uniform: declared name (struct members keep their dot) */
	char sem[16];  /* input: texcoord0-9, color0, wpos; vertex attribute: attr */
	int order;     /* declaration order (inputs, uniforms) */
	int sampler, coord; /* texel: sampler index, coordinate input base */
	float lit[4];
	int used, reg;
	int f16;    /* texel fetched as f16 (only the "return tex2D(...)" case) */
	int rows;   /* matrix uniform: rows (n is the columns); array uniform: elements,
	             * for an array of matrices the rows of all of them */
	int isarr;  /* array uniform */
	int whole;  /* int uniform: a float that holds a whole number */
	int mrows;  /* array of matrices: rows of one */
	int str;    /* array of structs: the struct's index + 1. rows: elements, n: 1 */
	int words;  /* and the words of an element */
	int parent; /* matrix row: the matrix's base + 1 */
	int asem;   /* vertex attribute: semantic code (0 none) */
	int asemi;  /* and its index */
	int far;    /* uniform that stays in memory */
	int mem;    /* B_DTEX: the base + 1 of the uniform (or element) it is loaded from */
	int loaded; /* it has been, in the code so far */
	int once;   /* a B_LITERAL the once-per-draw program works out */
	int named;  /* a B_LITERAL that program's text names already */
} base;

typedef struct {
	char name[64];
	char decl[72]; /* in the parameter table: element k of an array is NAME[k] */
	int order, used;
	int dep; /* read with smp2d in the code */
	int cube; /* a samplerCUBE */
} sampler;

/* O_MDP: a matrix times a vector, mul(M, v) (s[0] = v, mat = M);
 * O_DP4: one dp4 per matrix row into a vertex output (the legal form of a
 * whole O_MDP that goes straight to an output) */
/* O_SEL: lanes of s[0] where the lane's condition holds, else s[1];
 * O_RSQ, O_EXP, O_LOG: like O_RCP (one lane each, base 2 for exp and log);
 * O_LOGA: log2 of the absolute value.
 * O_FRC: s[0] - floor(s[0]); with an s[1], s[0] - floor(s[1]) (pixel shaders).
 * O_DP: the dot product of s[0] and s[1], 2 to 4 lanes, in one lane (pixel
 * shaders).
 * O_SMP: a texture read at a computed coordinate (dst a B_DTEX base).
 * O_LDR: words of a uniform that stays in memory (dst a B_DTEX base).
 * O_IDX: an element of a uniform array that is known when the shader runs:
 * row off of uniform mat, plus s[0] elements of 16 (vec3, vec4), 8 or 4
 * bytes; for an array of structs s[0] and off are words. Legalised to O_U16 and O_ADDR, which work out the address in an r
 * register, and an O_LDR from there.
 * Only in the legal list F: O_TST sets a predicate, O_PMOV is a predicated
 * move, O_STORE writes an internal register to r registers, O_SPEC waits for
 * texture reads, O_KILL discards (the end of phase 1), O_BR jumps to the next
 * O_LAB, O_CMOV takes the lanes of s[0] where s[2] is negative, else s[1]. */
enum { O_MOV, O_MUL, O_ADD, O_MIN, O_MAX, O_MAD, O_RCP, O_FRC, O_MDP, O_DP4, O_SEL, O_RSQ, O_EXP, O_LOG, O_SMP,
       O_TST, O_PMOV, O_STORE, O_SPEC, O_KILL, O_KSOP, O_KOR, O_KTST, O_DSX, O_DSY, O_LDR, O_CLIP, O_IDX, O_U16, O_ADDR, O_LOGA, O_DP, O_BR, O_LAB, O_CMOV };
static const char *const op_names[] = { "mov", "mul", "add", "min", "max", "mad", "rcp", "frc", "mdp", "dp4", "sel",
	                                    "rsq", "exp", "log", "smp", "tst", "pmov", "store", "spec", "kill",
	                                    "ksop", "kor", "ktst", "dsx", "dsy", "ldr", "clip", "idx", "u16", "addr", "log", "dp", "br", "lab", "cmov" };

#define DST_VOUT (-2) /* dst of an instruction writing a vertex output */

typedef struct {
	int op, dst; /* dst: temp base, -1 for the fragment output (f16), DST_VOUT */
	unsigned mask;
	val s[3];
	int neg; /* s[0] negated (src1 modifier); O_MAD: the product */
	int neg2;   /* O_MAD: s[2] negated */
	int abs[3]; /* the source without its sign, before neg */
	int form;   /* O_MAD in the legal list: 1 for mad2, whose sources can be any registers;
	             * O_SEL: 1 when s[0] may have been jumped over, 2 when s[1] may, 3 both */
	int jump;   /* in this block of G.jumps + 1: worked out only when its condition holds */
	int live;
	int mat;       /* O_MDP, O_DP4: the matrix base */
	int vout, off; /* DST_VOUT: output and word offset in it; for ops in
	                * G.ops, the output this op may write directly (-1) */
	int rpt;       /* repeats (merged moves, dp4 rows) */
	int lc[4];     /* O_SEL: condition of each lane */
	int cmp, half; /* O_TST: comparison of s[0] channel against 0 (or 0.5 when half) */
	int pdst;      /* O_TST: predicate written */
	int pred;      /* O_TST, O_PMOV, O_KILL: guard, 0 none, k+1 = pk, -(k+1) = !pk */
	int smp;       /* O_SMP: sampler index */
	int at;        /* O_LDR: the base + 1 that holds the address, or 0 */
	vcg_loc loc;
} irop;

typedef struct {
	char name[64];
	val v;
	uint64_t wmask; /* lanes written so far, 4 bits per struct member (outputs) */
	/* The value matters after the function returns (out parameters, static
	 * globals, outputs): a write after a return some pixels took must not
	 * change it for them. */
	int esc, global;
} var;

/* a vertex output */
typedef struct {
	int kind, index, n; /* kind 0 position, 1 color0, 2 texcoord, 3 psize, 4 clip distance */
	int tn;             /* components written; n - tn are filled in */
	int member;         /* member of the struct var holds, or -1 */
	char sname[16];     /* short-form name: position, color0, texcoordN, psize, clipN */
	char var[72];       /* the variable that holds it */
	int reg;            /* first o register */
	val v;
	vcg_loc loc;
} vout;

typedef struct {
	int kind, k, a, b, cmp, half;
	comp d;
} cond;

/* What a compile works with. Taken when it starts and given back when it
 * ends: a program with vcg in it doesn't carry it around. */
typedef struct {
	const vcg_unit *u;
	base *b;
	int maxb, maxops, maxc; /* room in b, ops and cn */
	int *tables[36];        /* see table() */
	int nb;
	sampler smp[16];
	int nsmp;
	irop *ops;
	int nops;
	var vars[MAXVARS];
	int nvars, scope;
	int depth;
	int returned;
	val ret;
	const vcg_func *entry, *fn; /* the function being run */
	int is_vertex;
	val roots[16]; /* values the program writes out (fragment: the color) */
	int nroots;
	vout vo[16];
	int nvo;
	int nglobv;     /* vars[0..nglobv): static globals, seen by every function */
	agg *ag;
	int nag, cag;
	char poison[16][160]; /* inputs that can't be read, and why */
	int npoison;
	/* conditions */
	cond *cn;
	int ncn;
	/* control flow while evaluating (see exec): path is the condition, relative
	 * to the current function's entry, under which the statement being
	 * evaluated runs; alive is the condition that the function has not
	 * returned yet; callpath is the absolute condition of the call site (for
	 * discard). rets are the function's returns so far, in order. */
	int path, alive, callpath;
	int callalive;  /* the functions calling this one have not returned */
	int killc;      /* discard: the pixel is discarded when this holds */
	int brk, cont;  /* break or continue seen in the loop body being run */
	int rtdepth;    /* runtime ifs being evaluated (break inside one is an error) */
	struct {
		int c;
		val v;
	} rets[256];
	int nrets;
	int has_kill;   /* the program discards: two phases */
	int kmask;      /* the kill goes through Sony's u8 test (_kmask literal) */
	int inloop;     /* loops being run in the current function */
	int looprt;     /* rtdepth when the innermost loop body started */
	int far_mode;   /* the uniforms don't fit: some stay in memory */
	int mem0, mem1; /* their copies in r registers are the bases from mem0 to mem1 - 1 */
	int others;     /* words the constant block needs besides them */
	int full;       /* and no guessing how long the code gets */
	int tight;      /* registers ran out (2: and answer_lanes went wrong): order_by_need, may_share, conditions first */
	struct {
		int c, side; /* the condition, and its value when the block is needed */
	} jumps[32];
	int njumps;
	int apart; /* a jump per pixel: neighbors can be at different places */
	struct place *outs; /* arguments of out parameters: 24 for each depth */
} state;
static state *g_state;
#define G (*g_state)

/* Why a compile stopped, when another way of going about it may help. */
enum { WHY_ANY, WHY_SIZE, WHY_REGS, WHY_ORDER };
static int g_why;
#define TOO_LARGE(loc, ...) (g_why = WHY_SIZE, vcg_error(loc, __VA_ARGS__))
#define NO_REGS(loc, ...) (g_why = WHY_REGS, vcg_error(loc, __VA_ARGS__))

/* A number for each value: table n, which nobody else uses. */
static int *table(int n)
{
	if (!G.tables[n])
		G.tables[n] = vcg_alloc(sizeof(int) * (size_t)G.maxb);
	return G.tables[n];
}
#define CLEAR(t) memset(t, 0, sizeof(int) * (size_t)G.maxb)

/* 32-entry vec4 swizzle table of the USSE (std then extended); facts from
 * the henkaku wiki, same table as tools/gxptool/usse.c. */
static const char *const kSwz4[32] = {
	"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "yzww", "xyzz", "xxyz",
	"xyxy", "xywz", "zxyw", "zwzw", "yzxz", "xxyy", "xzww", "xyz1",
	"yzxw", "zwxy", "xzwy", "yyww", "wyzw", "wzwz", "xyzx", "zzww",
	"xwzx", "yyyx", "yyyz", "xzyw", "xxxy", "zyxw", "yyzz", "zzzy",
};

/* ---- bases and values --------------------------------------------------- */

static int new_base(int kind, int n, const char *name, vcg_loc loc)
{
	if (G.nb == G.maxb)
		TOO_LARGE(loc, "shader too large (more than %d values)", G.maxb);
	base *b = &G.b[G.nb];
	memset(b, 0, sizeof(*b));
	b->kind = kind;
	b->n = n;
	b->reg = -1;
	b->coord = -1;
	if (name)
		snprintf(b->name, sizeof(b->name), "%s", name);
	return G.nb++;
}

static val vconst(float k, int n)
{
	val v;
	memset(&v, 0, sizeof(v));
	v.n = n;
	v.ty = TY_FLOAT;
	for (int i = 0; i < 4; i++) {
		v.c[i].base = -1;
		v.c[i].k = k;
	}
	return v;
}

static val vbase(int b)
{
	val v;
	memset(&v, 0, sizeof(v));
	v.n = G.b[b].n;
	v.ty = TY_FLOAT;
	for (int i = 0; i < v.n; i++) {
		v.c[i].base = b;
		v.c[i].ch = i;
	}
	return v;
}

static int all_const(const val *v)
{
	for (int i = 0; i < v->n; i++)
		if (v->c[i].base >= 0)
			return 0;
	return 1;
}

static int all_equal_const(const val *v, float k)
{
	for (int i = 0; i < v->n; i++)
		if (v->c[i].base >= 0 || v->c[i].k != k)
			return 0;
	return 1;
}

static int is_arr(const val *v)
{
	return v->mat1 ? G.b[v->mat1 - 1].isarr : v->agg && G.ag[v->agg - 1].kind == A_ARRAY;
}

static int is_mat(const val *v)
{
	return v->mat1 ? !G.b[v->mat1 - 1].isarr : v->agg && G.ag[v->agg - 1].kind == A_MATRIX;
}

/* v must be a scalar or vector (or a sampler, which callers check) */
static void no_matrix(const val *v, vcg_loc loc)
{
	if (v->ty == TY_VOID)
		vcg_error(loc, "%s", G.poison[v->sampler]);
	if (is_mat(v))
		vcg_error(loc, "a matrix can only be used with mul() or indexed with [row]");
	if (is_arr(v))
		vcg_error(loc, "an array can only be used one element at a time");
	if (v->agg)
		vcg_error(loc, "a struct can only be copied, passed on, or used one member at a time");
}

/* a value that can't be used, and what to say when it is */
static val bad_val(const char *why)
{
	val v;
	memset(&v, 0, sizeof(v));
	v.ty = TY_VOID;
	for (v.sampler = 0; v.sampler < G.npoison; v.sampler++)
		if (!strcmp(G.poison[v.sampler], why))
			return v;
	if (G.npoison == 16)
		v.sampler = 15;
	else
		G.npoison++;
	snprintf(G.poison[v.sampler], sizeof(G.poison[0]), "%s", why);
	return v;
}

static val new_agg(int kind, int sidx, int n)
{
	if (G.nag == G.cag) {
		agg *a = vcg_alloc(sizeof(agg) * (size_t)(G.cag * 2 + 256));
		if (G.nag)
			memcpy(a, G.ag, sizeof(agg) * (size_t)G.nag);
		G.ag = a;
		G.cag = G.cag * 2 + 256;
	}
	agg *g = &G.ag[G.nag++];
	g->kind = kind;
	g->sidx = sidx;
	g->n = n;
	g->m = vcg_alloc(sizeof(val) * (size_t)n);
	val v;
	memset(&v, 0, sizeof(v));
	v.ty = TY_FLOAT;
	v.agg = G.nag;
	return v;
}

static val bcast(val v, int n, vcg_loc loc)
{
	no_matrix(&v, loc);
	if (v.ty == TY_SAMPLER2D)
		vcg_error(loc, "a sampler can only be passed to tex2D");
	if (v.n == n)
		return v;
	if (v.n == 1) {
		for (int i = 1; i < n; i++)
			v.c[i] = v.c[0];
		v.n = n;
		return v;
	}
	if (v.n > n) {
		v.n = n; /* Cg truncates silently in these cases */
		return v;
	}
	vcg_error(loc, "can't use a %d-component value where %d components are needed", v.n, n);
}

static int special_char(float k)
{
	if (k == 0.0f) return '0';
	if (k == 1.0f) return '1';
	if (k == 2.0f) return '2';
	if (k == 0.5f) return 'h';
	return 0;
}

static int literal(const float *k, int n, vcg_loc loc)
{
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_LITERAL && !G.b[i].once && G.b[i].n == n && memcmp(G.b[i].lit, k, sizeof(float) * (size_t)n) == 0)
			return i;
	char name[16];
	int count = 0;
	for (int i = 0; i < G.nb; i++)
		count += G.b[i].kind == B_LITERAL;
	snprintf(name, sizeof(name), "_k%d", count);
	int b = new_base(B_LITERAL, n, name, loc);
	memcpy(G.b[b].lit, k, sizeof(float) * (size_t)n);
	return b;
}

/* ---- conditions ---------------------------------------------------------- */

static int c_new(int kind, int a, int b, vcg_loc loc)
{
	if (G.ncn == G.maxc)
		TOO_LARGE(loc, "shader too large (more than %d conditions)", G.maxc);
	int h = G.ncn++;
	memset(&G.cn[h], 0, sizeof(G.cn[h]));
	G.cn[h].kind = kind;
	G.cn[h].a = a;
	G.cn[h].b = b;
	return h;
}

static int c_is_const(int h) { return G.cn[h].kind == C_CONST; }

/* the leaf "d CMP 0" (or 0.5 when half) */
static int c_leaf(comp d, int cmp, int half, vcg_loc loc)
{
	if (d.base < 0) {
		float x = d.k - (half ? 0.5f : 0.0f);
		int r;
		switch (cmp) {
		case CMP_LT: r = x < 0; break;
		case CMP_GE: r = x >= 0; break;
		case CMP_GT: r = x > 0; break;
		case CMP_LE: r = x <= 0; break;
		case CMP_EQ: r = x == 0; break;
		default: r = x != 0; break;
		}
		return r ? C_TRUE : C_FALSE;
	}
	for (int i = 2; i < G.ncn; i++)
		if (G.cn[i].kind == C_LEAF && G.cn[i].cmp == cmp && G.cn[i].half == half && G.cn[i].d.base == d.base &&
		    G.cn[i].d.ch == d.ch)
			return i;
	int h = c_new(C_LEAF, 0, 0, loc);
	G.cn[h].d = d;
	G.cn[h].cmp = cmp;
	G.cn[h].half = half;
	return h;
}

static int c_and(int a, int b, vcg_loc loc)
{
	if (a == C_FALSE || b == C_FALSE)
		return C_FALSE;
	if (a == C_TRUE)
		return b;
	if (b == C_TRUE || a == b)
		return a;
	for (int i = 2; i < G.ncn; i++)
		if (G.cn[i].kind == C_AND && ((G.cn[i].a == a && G.cn[i].b == b) || (G.cn[i].a == b && G.cn[i].b == a)))
			return i;
	return c_new(C_AND, a, b, loc);
}

static int c_or(int a, int b, vcg_loc loc)
{
	if (a == C_TRUE || b == C_TRUE)
		return C_TRUE;
	if (a == C_FALSE)
		return b;
	if (b == C_FALSE || a == b)
		return a;
	for (int i = 2; i < G.ncn; i++)
		if (G.cn[i].kind == C_OR && ((G.cn[i].a == a && G.cn[i].b == b) || (G.cn[i].a == b && G.cn[i].b == a)))
			return i;
	return c_new(C_OR, a, b, loc);
}

/* not h, pushed down to the leaves (De Morgan; NaN aside, !(d < 0) is d >= 0) */
static int c_not(int h, vcg_loc loc)
{
	if (G.cn[h].kind == C_CONST)
		return h == C_TRUE ? C_FALSE : C_TRUE;
	if (G.cn[h].kind == C_LEAF)
		return c_leaf(G.cn[h].d, G.cn[h].cmp ^ 1, G.cn[h].half, loc);
	int b = c_not(G.cn[h].b, loc), a = c_not(G.cn[h].a, loc);
	return G.cn[h].kind == C_AND ? c_or(a, b, loc) : c_and(a, b, loc);
}

/* (c and a) or (not c and b) */
static int c_sel(int c, int a, int b, vcg_loc loc)
{
	if (a == b)
		return a;
	int other = c_and(c_not(c, loc), b, loc);
	return c_or(c_and(c, a, loc), other, loc);
}

static val vbool(int h, int n)
{
	val v;
	memset(&v, 0, sizeof(v));
	v.n = n;
	v.ty = TY_BOOL;
	for (int i = 0; i < 4; i++) {
		v.c[i].base = -1;
		v.c[i].cn = h;
		v.c[i].k = h == C_TRUE;
	}
	return v;
}

/* ---- ops ------------------------------------------------------------------ */

/* Everything from here to call() adds instructions as it runs, so never put
 * two such calls in one argument list: C leaves their order open, and the
 * shader would depend on the compiler vcg was built with. Name the results
 * first. The orders used are the ones GCC gave, which the expected files
 * and the shaders run on hardware have. */
static irop *add_op(int op, int dst, unsigned mask, vcg_loc loc)
{
	if (G.nops == G.maxops)
		TOO_LARGE(loc, "shader too large (more than %d operations)", G.maxops);
	irop *o = &G.ops[G.nops++];
	memset(o, 0, sizeof(*o));
	o->op = op;
	o->dst = dst;
	o->mask = mask;
	o->loc = loc;
	return o;
}

static int same_val(const val *a, const val *b)
{
	if (a->n != b->n || a->mat1 != b->mat1 || a->agg != b->agg)
		return 0;
	for (int i = 0; i < a->n; i++)
		if (a->c[i].base != b->c[i].base || (a->c[i].base >= 0 ? a->c[i].ch != b->c[i].ch : a->c[i].k != b->c[i].k))
			return 0;
	return 1;
}

/* the temporary of an op already computed with the same sources */
static int reuse_op(int op, unsigned mask, const val *s0, const val *s1, int neg)
{
	/* a long pixel shader looks back a little only: this runs for every op */
	for (int i = G.is_vertex || G.nops < 128 ? 0 : G.nops - 128; i < G.nops; i++) {
		const irop *o = &G.ops[i];
		if (o->op == op && o->mask == mask && o->neg == neg && same_val(&o->s[0], s0) &&
		    (!s1 || same_val(&o->s[1], s1)))
			return o->dst;
	}
	return -1;
}

static float fold1(int op, float a, float b, int neg)
{
	if (neg)
		a = -a;
	switch (op) {
	case O_MUL: return a * b;
	case O_ADD: return a + b;
	case O_MIN: return fminf(a, b);
	default: return fmaxf(a, b);
	}
}

static val to_float(val v, vcg_loc loc);

/* a OP b; neg negates a (so a - b is binop(O_ADD, b, a, 1)) */
static val binop1(int op, val a, val b, int neg, vcg_loc loc);
static val binop(int op, val a, val b, int neg, vcg_loc loc)
{
	int whole = a.isint && b.isint;
	val r = binop1(op, a, b, neg, loc);
	r.isint = whole;
	return r;
}

static val binop1(int op, val a, val b, int neg, vcg_loc loc)
{
	a = to_float(a, loc);
	b = to_float(b, loc);
	no_matrix(&a, loc);
	no_matrix(&b, loc);
	if (a.ty == TY_SAMPLER2D || b.ty == TY_SAMPLER2D)
		vcg_error(loc, "a sampler can only be passed to tex2D");
	int n = a.n > b.n ? a.n : b.n;
	if (a.n != b.n && a.n != 1 && b.n != 1)
		vcg_error(loc, "mixing %d- and %d-component values; use a swizzle to pick components", a.n, b.n);
	a = bcast(a, n, loc);
	b = bcast(b, n, loc);
	if (all_const(&a) && all_const(&b)) {
		val r = vconst(0, n);
		for (int i = 0; i < n; i++)
			r.c[i].k = fold1(op, a.c[i].k, b.c[i].k, neg);
		return r;
	}
	if (!neg && op == O_MUL && (all_equal_const(&b, 0.0f) || all_equal_const(&a, 0.0f))) return vconst(0, n);
	if (!neg && op == O_MUL && all_equal_const(&b, 1.0f)) return a;
	if (!neg && op == O_MUL && all_equal_const(&a, 1.0f)) return b;
	if (!neg && op == O_ADD && all_equal_const(&b, 0.0f)) return a;
	if (op == O_ADD && all_equal_const(&a, 0.0f)) return b;
	int t = reuse_op(op, (1u << n) - 1, &a, &b, neg);
	if (t >= 0)
		return vbase(t);
	t = new_base(B_TEMP, n, NULL, loc);
	irop *o = add_op(op, t, (1u << n) - 1, loc);
	o->s[0] = a;
	o->s[1] = b;
	o->neg = neg;
	return vbase(t);
}

/* An explicit move of v's variable lanes into one temporary (Sony moves a
 * vertex attribute into i0 once before the matrix maths); constant lanes
 * stay constants. Returns v unchanged when its variable lanes already sit
 * in one temporary. */
static val to_temp(val v, vcg_loc loc)
{
	unsigned m = 0;
	int b = -1, one = 1;
	for (int i = 0; i < v.n; i++)
		if (v.c[i].base >= 0) {
			m |= 1u << i;
			if (b >= 0 && v.c[i].base != b)
				one = 0;
			b = v.c[i].base;
		}
	if (!m || (one && G.b[b].kind == B_TEMP))
		return v;
	int t = new_base(B_TEMP, v.n, NULL, loc);
	irop *o = add_op(O_MOV, t, m, loc);
	o->s[0] = v;
	for (int i = 0; i < v.n; i++)
		if (m >> i & 1) {
			v.c[i].base = t;
			v.c[i].ch = i;
		}
	return v;
}

static float fold_un(int op, float x)
{
	switch (op) {
	case O_RCP: return 1.0f / x;
	case O_RSQ: return 1.0f / sqrtf(x);
	case O_EXP: return exp2f(x);
	case O_LOGA: return log2f(fabsf(x));
	default: return log2f(x);
	}
}

/* rcp, rsq, exp (2^x) or log (log2) per lane: one instruction per distinct
 * channel (the vcomp group writes one lane and reads one channel) */
static val vunary(int op, val v, vcg_loc loc)
{
	v.isint = 0;
	v = to_float(v, loc);
	no_matrix(&v, loc);
	/* 1 / (1 / x): what dividing by a sqrt gives */
	for (int i = G.nops - 1; op == O_RCP && !G.is_vertex && v.n && v.c[0].base >= 0 && i >= 0 && i > G.nops - 128; i--) {
		if (G.ops[i].dst != v.c[0].base)
			continue;
		int same = G.ops[i].op == O_RCP;
		for (int l = 1; l < v.n; l++)
			same &= v.c[l].base == v.c[0].base;
		if (!same)
			break;
		val r = v;
		for (int l = 0; l < v.n; l++)
			r.c[l] = G.ops[i].s[0].c[v.c[l].ch];
		return r;
	}
	if (v.ty == TY_SAMPLER2D)
		vcg_error(loc, "a sampler can only be passed to tex2D");
	val src = v, r = v;
	int n = 0;
	src.n = 0;
	for (int i = 0; i < v.n; i++) {
		if (v.c[i].base < 0) {
			if (op == O_RCP && v.c[i].k == 0.0f)
				vcg_error(loc, "division by zero");
			r.c[i].k = fold_un(op, v.c[i].k);
			continue;
		}
		int j;
		for (j = 0; j < n && !(src.c[j].base == v.c[i].base && src.c[j].ch == v.c[i].ch); j++)
			;
		if (j == n)
			src.c[n++] = v.c[i];
		r.c[i].ch = j;
	}
	if (!n)
		return r;
	src.n = n;
	int t = reuse_op(op, (1u << n) - 1, &src, NULL, 0);
	if (t < 0) {
		t = new_base(B_TEMP, n, NULL, loc);
		irop *o = add_op(op, t, (1u << n) - 1, loc);
		o->s[0] = src;
	}
	for (int i = 0; i < v.n; i++)
		if (v.c[i].base >= 0)
			r.c[i].base = t;
	return r;
}

/* Pixel shaders: the operation that worked out all of v, its lanes in order,
 * or NULL */
static const irop *made_by(const val *v)
{
	if (G.is_vertex || v->n < 1 || v->ty == TY_BOOL || v->c[0].base < 0)
		return NULL;
	for (int l = 0; l < v->n; l++)
		if (v->c[l].base != v->c[0].base || v->c[l].ch != l)
			return NULL;
	for (int i = G.nops - 1; i >= 0 && i > G.nops - 128; i--)
		if (G.ops[i].dst == v->c[0].base)
			return G.ops[i].mask == (1u << v->n) - 1 ? &G.ops[i] : NULL;
	return NULL;
}

/* 1 / (k * v) in *r where v is constants times 1 / x, as a length or a sqrt
 * is: x times a constant, and no reciprocal at all */
static int scaled_rcp(val v, float k, val *r, vcg_loc loc)
{
	const irop *o;
	while ((o = made_by(&v)) && o->op == O_MUL && !o->neg) {
		int c = all_const(&o->s[0]) ? 0 : 1;
		if (!all_const(&o->s[c]) || !all_equal_const(&o->s[c], o->s[c].c[0].k))
			return 0;
		k *= o->s[c].c[0].k;
		v = o->s[1 - c];
	}
	if (!o || o->op != O_RCP || !isfinite(1.0f / k) || 1.0f / k == 0.0f)
		return 0;
	*r = binop(O_MUL, o->s[0], vconst(1.0f / k, v.n), 0, loc);
	return 1;
}

/* clamp: max(min(v, high), low), as Cg defines it and Sony's compiler does.
 * The order decides what becomes of a v that is not a number: the upper
 * limit. vitaGL's lighting gives that for a shininess of 0 (run 81). */
static val limit(val v, val low, val high, vcg_loc loc)
{
	return binop(O_MAX, binop(O_MIN, v, high, 0, loc), low, 0, loc);
}

/* a / b; a constant b folds into a multiply, otherwise a * rcp(b) */
static val vdiv(val a, val b, vcg_loc loc)
{
	a.isint = b.isint = 0;
	no_matrix(&a, loc);
	no_matrix(&b, loc);
	if (all_const(&b)) {
		for (int i = 0; i < b.n; i++) {
			if (b.c[i].k == 0.0f)
				vcg_error(loc, "division by zero");
			b.c[i].k = 1.0f / b.c[i].k;
		}
		return binop(O_MUL, a, b, 0, loc);
	}
	if (a.n != b.n && a.n != 1 && b.n != 1)
		vcg_error(loc, "mixing %d- and %d-component values; use a swizzle to pick components", a.n, b.n);
	val r;
	if (scaled_rcp(b, 1, &r, loc))
		return binop(O_MUL, a, r, 0, loc);
	return binop(O_MUL, a, vunary(O_RCP, b, loc), 0, loc);
}

/* frac(v) = v - floor(v), the frc instruction */
/* ddx (O_DSX) and ddy (O_DSY): the value one pixel to the right, or down,
 * minus this one's */
static val vderiv(int op, val v, vcg_loc loc)
{
	if (G.is_vertex)
		vcg_error(loc, "%s is only for fragment shaders", op == O_DSX ? "ddx" : "ddy");
	v.isint = 0;
	v = bcast(v, v.n, loc);
	if (all_const(&v))
		return vconst(0, v.n);
	int t = reuse_op(op, (1u << v.n) - 1, &v, NULL, 0);
	if (t >= 0)
		return vbase(t);
	t = new_base(B_TEMP, v.n, NULL, loc);
	irop *o = add_op(op, t, (1u << v.n) - 1, loc);
	o->s[0] = v;
	return vbase(t);
}

static val vfrc(val v, vcg_loc loc)
{
	v.isint = 0;
	v = bcast(v, v.n, loc);
	if (all_const(&v)) {
		for (int i = 0; i < v.n; i++)
			v.c[i].k -= floorf(v.c[i].k);
		return v;
	}
	int t = reuse_op(O_FRC, (1u << v.n) - 1, &v, NULL, 0);
	if (t >= 0)
		return vbase(t);
	t = new_base(B_TEMP, v.n, NULL, loc);
	irop *o = add_op(O_FRC, t, (1u << v.n) - 1, loc);
	o->s[0] = v;
	return vbase(t);
}

/* sin(v), or cos(v). The GPU has no instruction for them, so: turns, folded
 * into the quarter turn on either side of 0 where sin has the same value,
 * then a polynomial with the least largest error there (3e-9). */
static val vsin(val v, int cosine, vcg_loc loc)
{
	static const float poly[5] = { 6.283185005f, -41.34165573f, 81.60100555f, -76.54978180f, 39.53670120f };
	v = to_float(v, loc);
	if (all_const(&v)) {
		for (int i = 0; i < v.n; i++)
			v.c[i].k = cosine ? cosf(v.c[i].k) : sinf(v.c[i].k);
		return v;
	}
	val t = binop(O_MUL, v, vconst(0.159154943f, v.n), 0, loc);
	if (!cosine)
		t = binop(O_ADD, t, vconst(-0.25f, v.n), 0, loc);
	t = binop(O_ADD, vfrc(t, loc), vconst(-0.5f, v.n), 0, loc);
	t = binop(O_ADD, binop(O_MAX, t, t, 1, loc), vconst(-0.25f, v.n), 0, loc);
	val q = binop(O_MUL, t, t, 0, loc), r = vconst(poly[4], v.n);
	for (int i = 3; i >= 0; i--) {
		r = binop(O_MUL, r, q, 0, loc);
		r = binop(O_ADD, r, vconst(poly[i], v.n), 0, loc);
	}
	return binop(O_MUL, r, t, 0, loc);
}

/* n words of uniform m from its row r on, as a value (for an array of
 * structs, from word r on) */
static val uniform_row(int m, int r, int n, vcg_loc loc)
{
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_UNIFORM && G.b[i].parent == m + 1 && G.b[i].order == r && (!G.b[m].str || G.b[i].n == n))
			return vbase(i);
	char nm[64];
	snprintf(nm, sizeof(nm), "%.56s[%d]", G.b[m].name, r);
	int b = new_base(B_UNIFORM, n, nm, loc);
	G.b[b].parent = m + 1;
	G.b[b].order = r;
	return vbase(b);
}

/* row r of matrix uniform m, as a value */
static val mat_row(int m, int r, vcg_loc loc) { return uniform_row(m, r, G.b[m].n, loc); }

/* Where the members of a struct are in an array of them, in words, as Sony's
 * compiler lays them out: one after the other, all but scalars on an even
 * word, and the next element too unless there are only scalars. Returns the
 * words of an element. */
static int struct_words(const vcg_struct *st, int *at)
{
	int w = 0, even = 0;
	for (int j = 0; j < st->nm; j++) {
		const vcg_type *t = &st->m[j].type;
		int rows = (t->arr ? t->arr : 1) * (t->rows ? t->rows : 1);
		even |= t->n > 1;
		if (t->n > 1)
			w = (w + 1) & ~1;
		if (at)
			at[j] = w;
		w += rows > 1 ? rows * (t->n >= 3 ? 4 : t->n) : t->n;
	}
	return even ? (w + 1) & ~1 : w;
}

/* mul(v, M): v[0] * M[0] + v[1] * M[1] + ... (rows of M). Sony's order: when
 * a component of v is the constant 1, that row is moved into an internal
 * register first and the others are added from the last row down
 * (RetroArch, SDL); otherwise row 0 times v.x comes first and the rest
 * follow in order (vita-shader-collection). The variable part of v goes
 * into one internal register first (i0.xxxx, i0.yyyy, ... in the mads). */
static val mul_vm(val v, int m, vcg_loc loc)
{
	int R = G.b[m].rows, C = G.b[m].n;
	if (v.n != R)
		vcg_error(loc, "mul(vector, matrix): the vector has %d components and the matrix %d rows", v.n, R);
	int nvar = 0;
	for (int i = 0; i < R; i++)
		nvar += v.c[i].base >= 0;
	if (nvar >= 2)
		v = to_temp(v, loc);
	int one = -1;
	for (int i = 0; i < R; i++)
		if (v.c[i].base < 0 && v.c[i].k == 1.0f)
			one = i;
	val acc = vconst(0, C), b;
	int have = 0;
	if (one >= 0) {
		acc = to_temp(mat_row(m, one, loc), loc);
		have = 1;
	}
	for (int k = 0; k < R; k++) {
		int i = one >= 0 ? R - 1 - k : k;
		if (i == one || (v.c[i].base < 0 && v.c[i].k == 0.0f))
			continue;
		b = bcast((val){ 1, TY_FLOAT, { v.c[i] }, 0, 0, 0, 0 }, C, loc);
		if (!have) {
			acc = binop(O_MUL, mat_row(m, i, loc), b, 0, loc);
			have = 1;
		} else
			acc = binop(O_ADD, binop(O_MUL, b, mat_row(m, i, loc), 0, loc), acc, 0, loc);
	}
	return acc;
}

/* mul(M, v): one dot product per row; kept whole (O_MDP) so that a result
 * going straight to an output becomes Sony's dp4 with repeats (ClassiCube) */
static val mul_mv(int m, val v, vcg_loc loc)
{
	int R = G.b[m].rows, C = G.b[m].n;
	if (v.n != C)
		vcg_error(loc, "mul(matrix, vector): the matrix has %d columns and the vector %d components", C, v.n);
	if (all_const(&v)) {
		/* rows times constants: no dot product instruction needed */
		val acc = vconst(0, R);
		for (int j = 0; j < C; j++) {
			if (v.c[j].k == 0.0f)
				continue;
			val col = vconst(0, R);
			for (int r = 0; r < R; r++)
				col.c[r] = mat_row(m, r, loc).c[j];
			acc = binop(O_ADD, binop(O_MUL, col, vconst(v.c[j].k, R), 0, loc), acc, 0, loc);
		}
		return acc;
	}
	int t = new_base(B_TEMP, R, NULL, loc);
	irop *o = add_op(O_MDP, t, (1u << R) - 1, loc);
	o->s[0] = v;
	o->mat = m;
	for (int r = 0; r < R; r++)
		(void)mat_row(m, r, loc);
	return vbase(t);
}

/* ---- selects, bools and comparisons (milestone 4) ------------------------- */

static int same_comp(const comp *a, const comp *b)
{
	if (a->base != b->base)
		return 0;
	return a->base >= 0 ? a->ch == b->ch : a->k == b->k;
}

/* bool vector of n lanes from v (one lane broadcast) */
static val bool_bcast(val v, int n, vcg_loc loc)
{
	if (v.n == n)
		return v;
	if (v.n == 1) {
		for (int i = 1; i < n; i++)
			v.c[i] = v.c[0];
		v.n = n;
		return v;
	}
	if (v.n > n) {
		v.n = n;
		return v;
	}
	vcg_error(loc, "can't use a %d-component value where %d components are needed", v.n, n);
}

static val to_bool(val v, vcg_loc loc)
{
	if (v.ty == TY_BOOL)
		return v;
	no_matrix(&v, loc);
	if (v.ty == TY_SAMPLER2D)
		vcg_error(loc, "a sampler can't be used as a condition");
	val r = vbool(C_FALSE, v.n);
	for (int i = 0; i < v.n; i++)
		r.c[i].cn = c_leaf(v.c[i], CMP_NE, 0, loc);
	return r;
}

/* c ? a : b, lane by lane. Lanes whose condition is known, or whose two
 * values are the same, cost nothing; the others become one O_SEL op, which
 * is legalised as a move of b and a predicated move of a (Sony's FXAA). */
static val vsel(val c, val a, val b, vcg_loc loc)
{
	c = to_bool(c, loc);
	if (a.ty == TY_SAMPLER2D || b.ty == TY_SAMPLER2D || a.mat1 || b.mat1 || a.agg || b.agg || a.ty == TY_VOID ||
	    b.ty == TY_VOID)
		vcg_error(loc, "?: and if can only choose between scalar and vector values");
	int n = a.n > b.n ? a.n : b.n;
	if (c.n > n)
		n = c.n;
	if (a.ty == TY_BOOL || b.ty == TY_BOOL) {
		a = bool_bcast(to_bool(a, loc), n, loc);
		b = bool_bcast(to_bool(b, loc), n, loc);
		c = bool_bcast(c, n, loc);
		val r = vbool(C_FALSE, n);
		for (int i = 0; i < n; i++)
			r.c[i].cn = c_sel(c.c[i].cn, a.c[i].cn, b.c[i].cn, loc);
		return r;
	}
	if ((a.n != n && a.n != 1) || (b.n != n && b.n != 1) || (c.n != n && c.n != 1))
		vcg_error(loc, "mixing %d-, %d- and %d-component values in a choice", c.n, a.n, b.n);
	a = bcast(a, n, loc);
	b = bcast(b, n, loc);
	c = bool_bcast(c, n, loc);
	val r = a;
	r.isint = a.isint && b.isint;
	unsigned m = 0;
	for (int i = 0; i < n; i++) {
		int h = c.c[i].cn;
		if (h == C_TRUE)
			r.c[i] = a.c[i];
		else if (h == C_FALSE || same_comp(&a.c[i], &b.c[i]))
			r.c[i] = b.c[i];
		else
			m |= 1u << i;
	}
	if (!m)
		return r;
	int t = -1;
	for (int j = 0; j < G.nops && G.is_vertex && t < 0; j++) { /* as reuse_op */
		const irop *o = &G.ops[j];
		int same = o->op == O_SEL && o->mask == m && same_val(&o->s[0], &a) && same_val(&o->s[1], &b);
		for (int i = 0; i < 4 && same; i++)
			same = o->lc[i] == (i < n ? c.c[i].cn : C_FALSE);
		if (same)
			t = o->dst;
	}
	if (t < 0) {
		t = new_base(B_TEMP, n, NULL, loc);
		irop *o = add_op(O_SEL, t, m, loc);
		o->s[0] = a;
		o->s[1] = b;
		for (int i = 0; i < 4; i++)
			o->lc[i] = i < n ? c.c[i].cn : C_FALSE;
	}
	for (int i = 0; i < n; i++)
		if (m >> i & 1) {
			r.c[i].base = t;
			r.c[i].ch = i;
			r.c[i].cn = 0;
		}
	return r;
}

static val to_float(val v, vcg_loc loc)
{
	if (v.ty != TY_BOOL)
		return v;
	return vsel(v, vconst(1, v.n), vconst(0, v.n), loc);
}

static int cmp_code(const char *op)
{
	if (!strcmp(op, "<")) return CMP_LT;
	if (!strcmp(op, ">=")) return CMP_GE;
	if (!strcmp(op, ">")) return CMP_GT;
	if (!strcmp(op, "<=")) return CMP_LE;
	if (!strcmp(op, "==")) return CMP_EQ;
	if (!strcmp(op, "!=")) return CMP_NE;
	return -1;
}

/* a CMP b with the operands swapped (0 < y is y > 0) */
static int cmp_swap(int c)
{
	switch (c) {
	case CMP_LT: return CMP_GT;
	case CMP_GT: return CMP_LT;
	case CMP_LE: return CMP_GE;
	case CMP_GE: return CMP_LE;
	default: return c;
	}
}

/* a CMP b, lane by lane: the leaf (a - b) CMP 0. A constant 0 or 0.5 on
 * either side needs no subtraction: Sony's alpha test compares with c12
 * (0.5) directly. The lanes that do need one share one subtraction. */
static val vcmp(int cmp, val a, val b, vcg_loc loc)
{
	if (a.ty == TY_BOOL && b.ty == TY_BOOL && (cmp == CMP_EQ || cmp == CMP_NE)) {
		int n = a.n > b.n ? a.n : b.n;
		a = bool_bcast(a, n, loc);
		b = bool_bcast(b, n, loc);
		val r = vbool(C_FALSE, n);
		for (int i = 0; i < n; i++) {
			int x = a.c[i].cn, y = b.c[i].cn;
			r.c[i].cn = cmp == CMP_EQ ? c_sel(x, y, c_not(y, loc), loc) : c_sel(x, c_not(y, loc), y, loc);
		}
		return r;
	}
	a = to_float(a, loc);
	b = to_float(b, loc);
	no_matrix(&a, loc);
	no_matrix(&b, loc);
	if (a.ty == TY_SAMPLER2D || b.ty == TY_SAMPLER2D)
		vcg_error(loc, "a sampler can't be compared");
	int n = a.n > b.n ? a.n : b.n;
	if (a.n != b.n && a.n != 1 && b.n != 1)
		vcg_error(loc, "comparing %d- and %d-component values", a.n, b.n);
	a = bcast(a, n, loc);
	b = bcast(b, n, loc);
	val r = vbool(C_FALSE, n), da = vconst(0, 1), db = vconst(0, 1);
	int need[4], nk = 0;
	da.n = db.n = 0;
	for (int i = 0; i < n; i++) {
		comp x = a.c[i], y = b.c[i];
		need[i] = -1;
		if (x.base < 0 && y.base < 0) {
			comp d = x;
			d.k = x.k - y.k;
			r.c[i].cn = c_leaf(d, cmp, 0, loc);
		} else if (y.base < 0 && (y.k == 0.0f || y.k == 0.5f))
			r.c[i].cn = c_leaf(x, cmp, y.k == 0.5f, loc);
		else if (x.base < 0 && (x.k == 0.0f || x.k == 0.5f))
			r.c[i].cn = c_leaf(y, cmp_swap(cmp), x.k == 0.5f, loc);
		else {
			da.c[nk] = x;
			db.c[nk] = y;
			need[i] = nk++;
		}
	}
	if (nk) {
		da.n = db.n = nk;
		/* a - b; b - a for > and <= in pixel shaders, whose cmov tests for
		 * less than 0 */
		int swap = !G.is_vertex && (cmp == CMP_GT || cmp == CMP_LE);
		val d = swap ? binop(O_ADD, da, db, 1, loc) : binop(O_ADD, db, da, 1, loc);
		if (swap)
			cmp = cmp_swap(cmp);
		for (int i = 0; i < n; i++)
			if (need[i] >= 0)
				r.c[i].cn = c_leaf(d.c[need[i]], cmp, 0, loc);
	}
	return r;
}

/* the merge of two values of a variable after an if: then-value where h
 * holds, else-value elsewhere */
static val to_agg(val v, vcg_loc loc);

static val vmerge(int h, val t, val e, vcg_loc loc)
{
	if (t.ty == TY_VOID || e.ty == TY_VOID)
		return t.ty == TY_VOID ? t : e;
	if (t.agg && t.agg == e.agg)
		return t;
	if ((t.agg || e.agg) || ((t.mat1 || e.mat1) && t.mat1 != e.mat1)) {
		t = to_agg(t, loc);
		e = to_agg(e, loc);
		int n = G.ag[t.agg - 1].n;
		val r = new_agg(G.ag[t.agg - 1].kind, G.ag[t.agg - 1].sidx, n);
		for (int i = 0; i < n; i++) {
			val x = vmerge(h, G.ag[t.agg - 1].m[i], G.ag[e.agg - 1].m[i], loc);
			G.ag[r.agg - 1].m[i] = x;
		}
		return r;
	}
	if (t.ty == TY_SAMPLER2D || e.ty == TY_SAMPLER2D || t.mat1 || e.mat1) {
		if (t.ty == TY_SAMPLER2D && e.ty == TY_SAMPLER2D && t.sampler == e.sampler)
			return t;
		if (t.mat1 && t.mat1 == e.mat1)
			return t;
		vcg_error(loc, "a sampler or matrix variable gets different values in the two branches of an if");
	}
	if (t.n != e.n)
		vcg_error(loc, "a variable has %d components in one branch and %d in the other", t.n, e.n);
	if (t.ty == TY_BOOL || e.ty == TY_BOOL) {
		val r = vbool(C_FALSE, t.n);
		t = to_bool(t, loc);
		e = to_bool(e, loc);
		for (int i = 0; i < t.n; i++)
			r.c[i].cn = c_sel(h, t.c[i].cn, e.c[i].cn, loc);
		return r;
	}
	return vsel(vbool(h, 1), t, e, loc);
}

/* ---- evaluation ------------------------------------------------------------ */

static val eval(const vcg_node *n);
static void exec(const vcg_node *n);

static var *find_var(const char *name)
{
	for (int i = G.nvars - 1; i >= G.scope; i--)
		if (strcmp(G.vars[i].name, name) == 0)
			return &G.vars[i];
	for (int i = (G.scope < G.nglobv ? G.scope : G.nglobv) - 1; i >= 0; i--)
		if (strcmp(G.vars[i].name, name) == 0)
			return &G.vars[i];
	return NULL;
}

static void set_var(const char *name, val v, vcg_loc loc)
{
	if (G.nvars == MAXVARS)
		vcg_error(loc, "too many variables");
	var *x = &G.vars[G.nvars++];
	memset(x, 0, sizeof(*x));
	snprintf(x->name, sizeof(x->name), "%s", name);
	x->v = v;
}

static int reg_like(const char *s)
{
	static const char *const banks[] = { "r", "o", "pa", "sa", "i", "c", "idx" };
	if (strcmp(s, "out") == 0)
		return 1;
	for (unsigned i = 0; i < sizeof(banks) / sizeof(banks[0]); i++) {
		size_t l = strlen(banks[i]);
		if (strncmp(s, banks[i], l) == 0 && s[l] && strspn(s + l, "0123456789") == strlen(s + l))
			return 1;
	}
	return 0;
}

/* The name the short-form code uses for NAME: dots become '_', and a '_' goes
 * in front of one that is a register's, an output's or taken. The parameter
 * table keeps the name as it is. */
static void code_name(const char *name, char *o, size_t ol)
{
	static const char *const outs[] = { "position", "color0", "psize" };
	char s[72];
	snprintf(s, sizeof(s), "%.63s", name);
	for (char *q = s; *q; q++)
		if (*q == '.')
			*q = '_';
	for (int again = 1; again;) {
		again = reg_like(s) || (G.is_vertex && !strncmp(s, "texcoord", 8) && s[8] >= '0' && s[8] <= '9' && !s[9]) ||
		        (G.is_vertex && !strncmp(s, "clip", 4) && s[4] >= '0' && s[4] <= '7' && !s[5]);
		for (int i = 0; G.is_vertex && i < 3; i++)
			again |= !strcmp(s, outs[i]);
		for (int i = 0; i < G.nb; i++)
			again |= (G.b[i].kind == B_UNIFORM || G.b[i].kind == B_INPUT) && !strcmp(G.b[i].name, s);
		if (again) {
			memmove(s + 1, s, sizeof(s) - 1);
			s[0] = '_';
			s[63] = 0;
		}
	}
	snprintf(o, ol, "%.63s", s);
}

/* An array of structs: one uniform that stays in memory, read a member at a
 * time. */
static val struct_array(const char *name, vcg_type ty, int order, vcg_loc loc)
{
	const vcg_struct *st = &G.u->structs[ty.sidx];
	int b = 0;
	while (b < G.nb && !(G.b[b].kind == B_UNIFORM && !G.b[b].parent && !strcmp(G.b[b].decl, name)))
		b++;
	if (b == G.nb) {
		char code[64];
		for (int j = 0; j < st->nm; j++) {
			const vcg_type *t = &st->m[j].type;
			if (t->base == TY_SAMPLER2D || t->base == TY_SAMPLER_OTHER)
				vcg_error(st->loc, "samplers inside structs are not supported");
			if (t->base == TY_BOOL)
				vcg_error(loc, "uniform %s: only float, half, fixed and int uniforms are supported", name);
			if (t->rows && t->n < 2)
				vcg_error(loc, "uniform %s: matrices need 2 to 4 columns", name);
		}
		code_name(name, code, sizeof(code));
		new_base(B_UNIFORM, 1, code, loc);
		snprintf(G.b[b].decl, sizeof(G.b[b].decl), "%s", name);
		G.b[b].order = order;
		G.b[b].rows = ty.arr;
		G.b[b].isarr = 1;
		G.b[b].str = ty.sidx + 1;
		G.b[b].words = struct_words(st, NULL);
		G.b[b].far = 1;
		if (G.b[b].words * 4 * ty.arr > 65536)
			vcg_error(loc, "uniform %s takes more than 64 KB", name);
	}
	val v = vbase(b);
	v.mat1 = b + 1;
	return v;
}

/* name may be a struct member path (IN.texture_size): the parameter table
 * keeps the dot, the short-form code writes it with '_' */
static val uniform_val(const char *name, vcg_type ty, int order, vcg_loc loc)
{
	char code[64];
	if (ty.base == TY_STRUCT) {
		const vcg_struct *st = &G.u->structs[ty.sidx];
		if (ty.arr)
			return struct_array(name, ty, order, loc);
		val v = new_agg(A_STRUCT, ty.sidx, st->nm);
		for (int j = 0; j < st->nm; j++) {
			char nm[140];
			snprintf(nm, sizeof(nm), "%s.%s", name, st->m[j].name);
			if (strlen(nm) >= 64)
				vcg_error(loc, "name %s is too long", nm);
			if (st->m[j].type.base == TY_SAMPLER2D || st->m[j].type.base == TY_SAMPLER_OTHER)
				vcg_error(st->loc, "samplers inside structs are not supported");
			val x = uniform_val(nm, st->m[j].type, order + j, loc);
			G.ag[v.agg - 1].m[j] = x;
		}
		return v;
	}
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_UNIFORM && !G.b[i].parent && strcmp(G.b[i].decl, name) == 0) {
			val v = vbase(i);
			v.isint = ty.base == TY_INT;
			if (G.b[i].rows)
				v.mat1 = i + 1;
			return v;
		}
	if (ty.base == TY_BOOL)
		vcg_error(loc, "uniform %s: only float, half, fixed and int uniforms are supported", name);
	if (ty.rows && ty.n < 2)
		vcg_error(loc, "uniform %s: matrices need 2 to 4 columns", name);
	code_name(name, code, sizeof(code));
	int b = new_base(B_UNIFORM, ty.n, code, loc);
	snprintf(G.b[b].decl, sizeof(G.b[b].decl), "%s", name);
	G.b[b].order = order;
	G.b[b].rows = ty.arr ? ty.arr * (ty.rows ? ty.rows : 1) : ty.rows;
	G.b[b].isarr = ty.arr != 0;
	G.b[b].mrows = ty.rows;
	G.b[b].whole = ty.base == TY_INT;
	val v = vbase(b);
	v.isint = ty.base == TY_INT;
	if (G.b[b].rows)
		v.mat1 = b + 1;
	return v;
}

/* the declared name when the code's differs by more than its dots */
static const char *param_name(int b, char *o, size_t ol)
{
	char s[64];
	snprintf(s, sizeof(s), "%s", G.b[b].decl);
	for (char *q = s; *q; q++)
		if (*q == '.')
			*q = '_';
	if (!strcmp(s, G.b[b].name))
		snprintf(o, ol, "%s", G.b[b].kind == B_UNIFORM ? G.b[b].decl : G.b[b].name);
	else
		snprintf(o, ol, "%s", G.b[b].name);
	return o;
}

static val sampler_val(const char *name, vcg_type ty, int order, vcg_loc loc)
{
	int k;
	if (ty.arr) {
		/* a texture each, in units one after another */
		val v = new_agg(A_ARRAY, 0, ty.arr);
		for (int i = 0; i < ty.arr; i++) {
			char nm[80], code[80];
			vcg_type el = ty;
			el.arr = 0;
			snprintf(nm, sizeof(nm), "%.60s[%d]", name, i); /* as Sony names them */
			snprintf(code, sizeof(code), i ? "%.56s_%d" : "%.56s", name, i);
			val x = sampler_val(code, el, order, loc);
			snprintf(G.smp[x.sampler].decl, sizeof(G.smp[0].decl), "%.71s", nm);
			G.ag[v.agg - 1].m[i] = x;
		}
		return v;
	}
	for (k = 0; k < G.nsmp; k++)
		if (strcmp(G.smp[k].name, name) == 0)
			break;
	if (k == G.nsmp) {
		if (G.nsmp == 16)
			vcg_error(loc, "too many samplers");
		if (reg_like(name))
			vcg_error(loc, "sampler name %s clashes with a register name in gxptool short form; rename it", name);
		snprintf(G.smp[k].name, sizeof(G.smp[k].name), "%s", name);
		snprintf(G.smp[k].decl, sizeof(G.smp[k].decl), "%s", name);
		G.smp[k].order = order;
		G.smp[k].cube = ty.cube;
		G.nsmp++;
	}
	val v;
	memset(&v, 0, sizeof(v));
	v.ty = TY_SAMPLER2D;
	v.sampler = k;
	return v;
}

static val eval(const vcg_node *n);
static val conv(val v, vcg_type ty, vcg_loc loc);
static val init_val(const vcg_node *n, vcg_type ty);
static val mat_row(int m, int r, vcg_loc loc);

/* ---- structs, matrices and arrays ------------------------------------------ */

static int count(const val *v)
{
	if (v->agg)
		return G.ag[v->agg - 1].n;
	const base *b = &G.b[v->mat1 - 1];
	return b->mrows && b->isarr ? b->rows / b->mrows : b->rows;
}

/* n words at word off of an array of structs m, plus k words if k isn't NULL */
static val struct_read(int m, const val *k, int off, int n, vcg_loc loc)
{
	if (!k)
		return uniform_row(m, off, n, loc);
	for (int i = 0; i < G.nops; i++) {
		const irop *o = &G.ops[i];
		if (o->op == O_IDX && o->mat == m && o->off == off && G.b[o->dst].n == n && same_comp(&o->s[0].c[0], &k->c[0]))
			return vbase(o->dst);
	}
	int t = new_base(B_DTEX, n, "_elem", loc);
	irop *o = add_op(O_IDX, t, (1u << n) - 1, loc);
	o->s[0] = *k;
	o->mat = m;
	o->off = off;
	return vbase(t);
}

/* the element of an array of structs that starts at word off (plus k) */
static val struct_elem(int m, const val *k, int off, vcg_loc loc)
{
	const vcg_struct *st = &G.u->structs[G.b[m].str - 1];
	int at[16];
	struct_words(st, at);
	val r = new_agg(A_STRUCT, G.b[m].str - 1, st->nm);
	for (int j = 0; j < st->nm; j++) {
		const vcg_type *t = &st->m[j].type;
		int rows = t->rows ? t->rows : 1, step = t->n >= 3 ? 4 : t->n;
		val x = bad_val("an empty array"), all = x;
		if (t->arr)
			all = new_agg(A_ARRAY, 0, t->arr);
		for (int e = 0; e < (t->arr ? t->arr : 1); e++) {
			if (t->rows)
				x = new_agg(A_MATRIX, 0, rows);
			for (int i = 0; i < rows; i++) {
				val w = struct_read(m, k, off + at[j] + (e * rows + i) * step, t->n, loc);
				w.isint = t->base == TY_INT;
				if (t->rows)
					G.ag[x.agg - 1].m[i] = w;
				else
					x = w;
			}
			if (t->arr)
				G.ag[all.agg - 1].m[e] = x;
		}
		G.ag[r.agg - 1].m[j] = t->arr ? all : x;
	}
	return r;
}

/* member, row or element i */
static val part(const val *v, int i, vcg_loc loc)
{
	if (v->agg)
		return G.ag[v->agg - 1].m[i];
	if (G.b[v->mat1 - 1].str)
		return struct_elem(v->mat1 - 1, NULL, i * G.b[v->mat1 - 1].words, loc);
	int k = G.b[v->mat1 - 1].mrows;
	if (G.b[v->mat1 - 1].isarr && G.b[v->mat1 - 1].n == 1) {
		/* float k[N] is packed; operands name even registers, so element 3 is
		 * .y of the pair at 2 */
		val p = mat_row(v->mat1 - 1, i & ~1, loc);
		G.b[p.c[0].base].n = 2;
		p.c[0].ch = i & 1;
		p.n = 1;
		return p;
	}
	if (!G.b[v->mat1 - 1].isarr || !k)
		return mat_row(v->mat1 - 1, i, loc);
	val r = new_agg(A_MATRIX, 0, k);
	for (int j = 0; j < k; j++) {
		val x = mat_row(v->mat1 - 1, i * k + j, loc);
		G.ag[r.agg - 1].m[j] = x;
	}
	return r;
}

static int columns(const val *v)
{
	if (!v->agg && !v->mat1)
		return 0; /* callers check first */
	return v->agg ? G.ag[v->agg - 1].m[0].n : G.b[v->mat1 - 1].n;
}

/* a matrix or array uniform as a value whose parts can be replaced */
static val to_agg(val v, vcg_loc loc)
{
	if (v.agg)
		return v;
	if (!v.mat1)
		vcg_error(loc, "a value is a struct, matrix or array on one side only");
	int n = count(&v);
	val r = new_agg(is_arr(&v) ? A_ARRAY : A_MATRIX, 0, n);
	for (int i = 0; i < n; i++) {
		val x = part(&v, i, loc);
		G.ag[r.agg - 1].m[i] = x;
	}
	return r;
}

static val with_part(val v, int i, val x, vcg_loc loc)
{
	v = to_agg(v, loc);
	agg g = G.ag[v.agg - 1];
	val r = new_agg(g.kind, g.sidx, g.n);
	memcpy(G.ag[r.agg - 1].m, g.m, sizeof(val) * (size_t)g.n);
	G.ag[r.agg - 1].m[i] = x;
	return r;
}

static vcg_type member_type(vcg_type ty, int i)
{
	if (ty.arr)
		ty.arr = 0;
	else if (ty.base == TY_STRUCT)
		ty = G.u->structs[ty.sidx].m[i].type;
	else
		ty.rows = 0;
	return ty;
}

/* parts of a type: 0 for scalars and vectors */
static int type_parts(vcg_type ty)
{
	return ty.arr ? ty.arr : ty.base == TY_STRUCT ? G.u->structs[ty.sidx].nm : ty.rows;
}

static int type_kind(vcg_type ty) { return ty.arr ? A_ARRAY : ty.base == TY_STRUCT ? A_STRUCT : A_MATRIX; }

/* What a variable without a value holds: Cg leaves it undefined; 0 is safe. */
static val zero_val(vcg_type ty, vcg_loc loc)
{
	int n = type_parts(ty);
	if (n) {
		val r = new_agg(type_kind(ty), ty.sidx, n);
		for (int i = 0; i < n; i++) {
			val x = zero_val(member_type(ty, i), loc);
			G.ag[r.agg - 1].m[i] = x;
		}
		return r;
	}
	if (ty.base == TY_SAMPLER2D)
		return bad_val("a sampler is used before it has a value");
	if (ty.base == TY_SAMPLER_OTHER || ty.base == TY_VOID)
		vcg_error(loc, "a variable can't have this type");
	if (ty.base == TY_BOOL)
		return vbool(C_FALSE, ty.n);
	val r = vconst(0, ty.n);
	r.isint = ty.base == TY_INT;
	return r;
}

/* towards zero */
static val vtrunc(val v, vcg_loc loc)
{
	if (v.isint)
		return v;
	if (all_const(&v)) {
		for (int i = 0; i < v.n; i++)
			v.c[i].k = truncf(v.c[i].k);
	} else {
		/* -frac(-x) more than x below zero, frac(x) less above it */
		val up = binop(O_ADD, v, vfrc(binop(O_ADD, v, vconst(0, v.n), 1, loc), loc), 0, loc);
		val down = binop(O_ADD, vfrc(v, loc), v, 1, loc);
		v = vsel(vcmp(CMP_LT, v, vconst(0, 1), loc), up, down, loc);
	}
	v.isint = 1;
	return v;
}

/* v as a value of type ty */
static val conv(val v, vcg_type ty, vcg_loc loc)
{
	int n = type_parts(ty);
	if (v.ty == TY_VOID && !n && ty.base == TY_SAMPLER2D)
		no_matrix(&v, loc);
	if (n) {
		int scalar = !v.agg && !v.mat1 && v.n == 1 && v.ty != TY_SAMPLER2D && v.ty != TY_VOID;
		if (scalar) { /* (Output)0, float3x3 m = 0 */
			val r = new_agg(type_kind(ty), ty.sidx, n);
			for (int i = 0; i < n; i++) {
				val x = conv(v, member_type(ty, i), loc);
				G.ag[r.agg - 1].m[i] = x;
			}
			return r;
		}
		if (ty.arr ? !is_arr(&v) || count(&v) != n
		           : ty.base == TY_STRUCT ? !v.agg || G.ag[v.agg - 1].kind != A_STRUCT || G.ag[v.agg - 1].sidx != ty.sidx
		                                  : !is_mat(&v))
			vcg_error(loc, "this value is not the %s needed here",
			          ty.arr ? "array" : ty.base == TY_STRUCT ? G.u->structs[ty.sidx].name : "matrix");
		if (!ty.arr && ty.base != TY_STRUCT) {
			if (count(&v) < ty.rows || columns(&v) < ty.n)
				vcg_error(loc, "a %dx%d matrix is too small for a %dx%d one", count(&v), columns(&v), ty.rows, ty.n);
			if (count(&v) > ty.rows || columns(&v) > ty.n) { /* (float3x3)world */
				val r = new_agg(A_MATRIX, 0, n);
				for (int i = 0; i < n; i++) {
					val x = part(&v, i, loc);
					G.ag[r.agg - 1].m[i] = bcast(x, ty.n, loc);
				}
				return r;
			}
		}
		return v;
	}
	if (ty.base == TY_SAMPLER2D || ty.base == TY_SAMPLER_OTHER) {
		if (v.ty != TY_SAMPLER2D)
			vcg_error(loc, "a sampler is needed here");
		return v;
	}
	if (ty.base == TY_BOOL) {
		no_matrix(&v, loc);
		return bool_bcast(to_bool(v, loc), ty.n, loc);
	}
	no_matrix(&v, loc);
	v = bcast(to_float(v, loc), ty.n, loc);
	if (ty.base == TY_INT)
		return vtrunc(v, loc);
	v.isint = 0;
	return v;
}

/* the scalars of a { ... }, in order, as far as needed */
static int flatten(const vcg_node *n, comp *c, int k, int max)
{
	if (n->kind == N_LIST) {
		for (int i = 0; i < n->nlist; i++)
			k = flatten(n->list[i], c, k, max);
		return k;
	}
	val v = eval(n);
	no_matrix(&v, n->loc);
	v = to_float(v, n->loc);
	for (int i = 0; i < v.n; i++, k++)
		if (k < max)
			c[k] = v.c[i];
	return k;
}

/* the first value of something of type ty */
static val init_val(const vcg_node *n, vcg_type ty)
{
	if (n->kind != N_LIST)
		return conv(eval(n), ty, n->loc);
	int parts = type_parts(ty);
	if (parts && n->nlist == parts && !(ty.rows && !ty.arr && n->nlist * 1 != ty.rows)) {
		val r = new_agg(type_kind(ty), ty.sidx, parts);
		for (int i = 0; i < parts; i++) {
			val x = init_val(n->list[i], member_type(ty, i));
			G.ag[r.agg - 1].m[i] = x;
		}
		return r;
	}
	/* a flat list: { 1, 0, 0, 1 } for a float2x2, or for float2 k[2] */
	vcg_type el = ty;
	int per = ty.n;
	if (parts) {
		el = member_type(ty, 0);
		if (ty.base == TY_STRUCT || type_parts(el))
			vcg_error(n->loc, "this list has %d values where %d are needed", n->nlist, parts);
	}
	int want = parts ? parts * per : per;
	comp *c = vcg_alloc(sizeof(comp) * (size_t)want);
	int k = flatten(n, c, 0, want);
	if (k != want)
		vcg_error(n->loc, "this list has %d values where %d are needed", k, want);
	val r = parts ? new_agg(type_kind(ty), ty.sidx, parts) : vconst(0, per);
	for (int i = 0; i < (parts ? parts : 1); i++) {
		val x = vconst(0, per);
		for (int j = 0; j < per; j++)
			x.c[j] = c[i * per + j];
		x = conv(x, el, n->loc);
		if (!parts)
			return x;
		G.ag[r.agg - 1].m[i] = x;
	}
	return r;
}

static int member_index(const val *v, const char *name, vcg_loc loc)
{
	const vcg_struct *st = &G.u->structs[G.ag[v->agg - 1].sidx];
	for (int i = 0; i < st->nm; i++)
		if (!strcmp(st->m[i].name, name))
			return i;
	vcg_error(loc, "struct %s has no member %s", st->name, name);
}

static int is_struct(const val *v) { return v->agg && G.ag[v->agg - 1].kind == A_STRUCT; }

/* [k] of an array, matrix or vector: k as a number */
/* An index that is known only when the shader runs, on anything but a uniform
 * array: every element is looked at, and the last one whose number k reaches
 * is taken. That keeps an index past the ends at the ends. */
#define MAXCHOICE 64

static val lane_of(const val *a, int i)
{
	val r = *a;
	r.n = 1;
	r.c[0] = a->c[i];
	return r;
}

static val choose(const val *a, val k, vcg_loc loc)
{
	int n = a->mat1 || a->agg ? count(a) : a->n;
	if (n > MAXCHOICE)
		vcg_error(loc, "an index that is known only when the shader runs can choose from %d values at most; make "
		               "the array a uniform", MAXCHOICE);
	val r = bad_val("an empty array");
	for (int i = 0; i < n; i++) {
		val e = a->mat1 || a->agg ? part(a, i, loc) : lane_of(a, i);
		r = i ? vmerge(vcmp(CMP_GE, k, vconst((float)i, 1), loc).c[0].cn, e, r, loc) : e;
	}
	return r;
}

/* k = x + c with a constant c: x, and c added to *off. So a[i * 3 + 1] and
 * a[i * 3 + 2] work out one address. */
static val split_index(val k, int *off)
{
	for (int i = G.nops - 1; i >= 0 && k.c[0].base >= 0; i--) {
		const irop *o = &G.ops[i];
		if (o->dst != k.c[0].base || !(o->mask >> k.c[0].ch & 1))
			continue;
		if (o->op != O_ADD || o->neg)
			return k;
		for (int s = 0; s < 2; s++) {
			comp c = o->s[s].c[k.c[0].ch], x = o->s[1 - s].c[k.c[0].ch];
			if (c.base < 0 && c.k == floorf(c.k) && fabsf(c.k) < 4096 && x.base >= 0) {
				*off += (int)c.k;
				k.c[0] = x;
				return k;
			}
		}
		return k;
	}
	return k;
}

/* element k of uniform array a, read from memory while the shader runs */
static val index_uniform(const val *a, val k, vcg_loc loc)
{
	int m = a->mat1 - 1, rows = G.b[m].mrows ? G.b[m].mrows : 1, n = count(a), off = 0;
	int whole = k.isint;
	if (!G.b[m].str) /* there the last element + 1 can be far away */
		k = split_index(k, &off);
	/* Never far outside: a wrong address can stop the GPU. */
	k = binop(O_MIN, k, vconst((float)(n - 1), 1), 0, loc);
	k = binop(O_MAX, k, vconst(0, 1), 0, loc);
	if (!whole)
		k = binop(O_ADD, vfrc(k, loc), k, 1, loc);
	if (G.b[m].str) {
		k = binop(O_MUL, k, vconst((float)G.b[m].words, 1), 0, loc);
		return struct_elem(m, &k, 0, loc);
	}
	if (rows > 1)
		k = binop(O_MUL, k, vconst((float)rows, 1), 0, loc);
	val r = rows > 1 ? new_agg(A_MATRIX, 0, rows) : *a;
	for (int j = 0; j < rows; j++) {
		int t = new_base(B_DTEX, G.b[m].n, "_elem", loc);
		irop *o = add_op(O_IDX, t, (1u << G.b[m].n) - 1, loc);
		o->s[0] = k;
		o->mat = m;
		o->off = off * rows + j;
		if (rows == 1)
			return vbase(t);
		G.ag[r.agg - 1].m[j] = vbase(t);
	}
	return r;
}

/* a[k] with k known only when the shader runs? */
static int runs_index(const val *k)
{
	return k->n == 1 && k->ty != TY_BOOL && k->ty != TY_SAMPLER2D && !k->agg && !k->mat1 && !all_const(k);
}

static int index_of(const val *a, val k, vcg_loc loc)
{
	k = to_float(k, loc);
	int known = k.n == 1 && all_const(&k), n = a->mat1 || a->agg ? count(a) : a->n;
	int i = known ? (int)k.c[0].k : 0, ok = known && (float)i == k.c[0].k && i >= 0 && i < n;
	if (is_arr(a)) {
		if (!known)
			vcg_error(loc, "an array index must be known when the shader is compiled (constants and loop counters)");
		if (!ok)
			vcg_error(loc, "index %g is outside the array (%d elements)", k.c[0].k, n);
	} else if (!ok)
		vcg_error(loc, "a %s index must be a constant from 0 to %d", is_mat(a) ? "matrix row" : "vector", n - 1);
	return i;
}

static val vdot(val a, val b, vcg_loc loc)
{
	int n = a.n > b.n ? a.n : b.n;
	if (!G.is_vertex && n > 1 && !(all_const(&a) && all_const(&b))) {
		/* one instruction; lanes times a constant 0 are left out, and a
		 * single lane left is a multiply, or nothing at all by 1 */
		a = bcast(to_float(a, loc), n, loc);
		b = bcast(to_float(b, loc), n, loc);
		val x = a, y = b;
		int k = 0;
		for (int i = 0; i < n; i++)
			if (!(a.c[i].base < 0 && a.c[i].k == 0.0f) && !(b.c[i].base < 0 && b.c[i].k == 0.0f)) {
				x.c[k] = a.c[i];
				y.c[k++] = b.c[i];
			}
		x.n = y.n = k;
		x.isint = y.isint = 0;
		if (k >= 2) {
			int t = reuse_op(O_DP, 1, &x, &y, 0);
			if (t < 0) {
				t = new_base(B_TEMP, 1, NULL, loc);
				irop *o = add_op(O_DP, t, 1, loc);
				o->s[0] = x;
				o->s[1] = y;
			}
			return vbase(t);
		}
		if (!k)
			return vconst(0, 1);
		a = x;
		b = y;
	}
	val p = binop(O_MUL, a, b, 0, loc), r = p;
	r.n = 1;
	for (int i = 1; i < p.n; i++) {
		val l = p;
		l.n = 1;
		l.c[0] = p.c[i];
		r = binop(O_ADD, r, l, 0, loc);
	}
	return r;
}

/* v[0] * M[0] + v[1] * M[1] + ... */
static val row_sum(const val *v, const val *m, vcg_loc loc)
{
	val acc = vconst(0, columns(m));
	for (int i = 0; i < v->n; i++) {
		val k = *v, row = part(m, i, loc);
		k.n = 1;
		k.c[0] = v->c[i];
		if (k.c[0].base < 0 && k.c[0].k == 0)
			continue;
		acc = binop(O_ADD, binop(O_MUL, bcast(k, row.n, loc), row, 0, loc), acc, 0, loc);
	}
	return acc;
}

/* a OP b with a matrix on one side or both, element by element */
static val mat_each(int op, val a, val b, int neg, vcg_loc loc)
{
	const val *m = is_mat(&a) ? &a : &b;
	int n = count(m), am = is_mat(&a), bm = is_mat(&b);
	if (am && bm && (count(&a) != count(&b) || columns(&a) != columns(&b)))
		vcg_error(loc, "the two matrices have different sizes");
	val r = new_agg(A_MATRIX, 0, n);
	for (int i = 0; i < n; i++) {
		val x = am ? part(&a, i, loc) : a, y = bm ? part(&b, i, loc) : b;
		if ((!am && a.n != 1) || (!bm && b.n != 1))
			vcg_error(loc, "a matrix and a vector are multiplied with mul()");
		val z = binop(op, x, y, neg, loc);
		G.ag[r.agg - 1].m[i] = z;
	}
	return r;
}

/* a OP b as the operators write it */
static val arith(char op, val a, val b, vcg_loc loc);

static val lookup(const char *name, vcg_loc loc)
{
	var *x = find_var(name);
	if (x)
		return x->v;
	for (int i = 0; i < G.u->nglobals; i++) {
		const vcg_global *g = &G.u->globals[i];
		if (strcmp(g->name, name) != 0)
			continue;
		if (g->type.base == TY_SAMPLER2D)
			return sampler_val(name, g->type, 1000 + i, loc);
		if (g->type.base == TY_SAMPLER_OTHER)
			vcg_error(loc, "only sampler2D is supported");
		if (g->is_const) {
			val v = init_val(g->init, g->type);
			if (!v.agg && !v.mat1 && !all_const(&v))
				vcg_error(g->loc, "const %s must be a constant", name);
			return v;
		}
		return uniform_val(name, g->type, 1000 + i, loc);
	}
	vcg_error(loc, "unknown name %s", name);
}

static int swz_index(char c)
{
	const char *p = strchr("xyzw", c);
	if (p)
		return (int)(p - "xyzw");
	p = strchr("rgba", c);
	return p ? (int)(p - "rgba") : -1;
}

static void parse_swz(const char *s, int n, int *idx, int *len, vcg_loc loc)
{
	int set = -1;
	*len = (int)strlen(s);
	if (*len < 1 || *len > 4)
		vcg_error(loc, "bad swizzle .%s", s);
	for (int i = 0; i < *len; i++) {
		int k = swz_index(s[i]);
		int this_set = strchr("xyzw", s[i]) ? 0 : 1;
		if (k < 0 || (set >= 0 && set != this_set))
			vcg_error(loc, "bad swizzle .%s", s);
		set = this_set;
		if (k >= n)
			vcg_error(loc, "swizzle .%s reads past a %d-component value", s, n);
		idx[i] = k;
	}
}

static val call(const vcg_node *n);

static val arith(char op, val a, val b, vcg_loc loc)
{
	int m = is_mat(&a) || is_mat(&b);
	switch (op) {
	case '+': return m ? mat_each(O_ADD, a, b, 0, loc) : binop(O_ADD, a, b, 0, loc);
	case '-': return m ? mat_each(O_ADD, b, a, 1, loc) : binop(O_ADD, b, a, 1, loc);
	case '*': return m ? mat_each(O_MUL, a, b, 0, loc) : binop(O_MUL, a, b, 0, loc);
	}
	if (m) {
		if (is_mat(&b))
			vcg_error(loc, "can't divide by a matrix");
		return mat_each(O_MUL, a, vdiv(vconst(1, 1), b, loc), 0, loc);
	}
	if (!a.isint || !b.isint)
		return vdiv(a, b, loc);
	/* whole numbers: 7 / 2 is 3. Half a step away from zero first, so that
	 * 6 * (1 / 3) can't land just below 2. */
	no_matrix(&a, loc);
	no_matrix(&b, loc);
	if (all_const(&a) && all_const(&b))
		return vtrunc(vdiv(a, b, loc), loc);
	if (!all_const(&b))
		vcg_error(loc, "whole numbers can only be divided by a constant; make one side a float");
	val h = vconst(0.5f, 1);
	if (all_const(&a))
		vcg_error(loc, "whole numbers can only be divided by a constant; make one side a float");
	val q = vsel(vcmp(CMP_LT, a, vconst(0, 1), loc), vconst(-0.5f, a.n), bcast(h, a.n, loc), loc);
	q = binop(O_ADD, a, q, 0, loc);
	/* the sign of the divisor belongs to the result, not to the half step */
	return vtrunc(vdiv(q, b, loc), loc);
}

/* %, &, << and >> of whole numbers, kept as floats: exact up to 2^24. The
 * right side is a constant. */
static val whole_op(char op, val a, val b, vcg_loc loc)
{
	no_matrix(&a, loc);
	no_matrix(&b, loc);
	a = to_float(a, loc);
	b = to_float(b, loc);
	if (!a.isint || !b.isint)
		vcg_error(loc, "%% & << and >> are for whole numbers; use fmod() for floats");
	if (b.n != 1 || !all_const(&b) || b.c[0].k < 0 || (op == '%' && b.c[0].k == 0))
		vcg_error(loc, "the right side of %% & << and >> must be a constant whole number from 0 up");
	float k = b.c[0].k, step;
	if (op == '%')
		return binop(O_ADD, binop(O_MUL, b, arith('/', a, b, loc), 0, loc), a, 1, loc);
	if (op == '<' || op == '>')
		step = exp2f(k);
	else {
		step = k + 1;
		if (exp2f(floorf(log2f(step) + 0.5f)) != step)
			vcg_error(loc, "& only takes the low bits: 1, 3, 7, 15 and so on");
	}
	if (op == '<') {
		b.c[0].k = step;
		return binop(O_MUL, a, b, 0, loc);
	}
	/* a / step rounded down, exact for powers of two */
	val q = binop(O_MUL, a, vconst(1.0f / step, 1), 0, loc);
	if (all_const(&q))
		for (int i = 0; i < q.n; i++)
			q.c[i].k = floorf(q.c[i].k);
	else
		q = binop(O_ADD, vfrc(q, loc), q, 1, loc);
	if (op == '&')
		q = binop(O_ADD, binop(O_MUL, q, vconst(step, 1), 0, loc), a, 1, loc);
	q.isint = 1;
	return q;
}

static val eval(const vcg_node *n)
{
	switch (n->kind) {
	case N_NUM:
	{
		val v = vconst((float)n->num, 1);
		v.isint = n->is_int;
		return v;
	}
	case N_IDENT:
		return lookup(n->name, n->loc);
	case N_SWZ: {
		val a = eval(n->a), r;
		if (is_struct(&a)) {
			r = G.ag[a.agg - 1].m[member_index(&a, n->name, n->loc)];
			if (r.ty == TY_VOID)
				no_matrix(&r, n->loc);
			return r;
		}
		if (is_mat(&a) && n->name[0] == '_') {
			/* M._m01 or M._12, or up to four of them */
			const char *p = n->name;
			r = vconst(0, 0);
			while (*p == '_' && r.n < 4) {
				int zero = p[1] == 'm', i = p[1 + zero] - '1' + zero, j = p[1 + zero] ? p[2 + zero] - '1' + zero : -1;
				if (i < 0 || i >= count(&a) || j < 0 || j >= columns(&a))
					break;
				r.c[r.n++] = part(&a, i, n->loc).c[j];
				p += 3 + zero;
			}
			if (*p)
				vcg_error(n->loc, "bad matrix element .%s", n->name);
			return r;
		}
		int idx[4], len;
		no_matrix(&a, n->loc);
		if (a.ty == TY_SAMPLER2D)
			vcg_error(n->loc, "can't swizzle a sampler");
		parse_swz(n->name, a.n, idx, &len, n->loc);
		r = a;
		r.n = len;
		for (int i = 0; i < len; i++)
			r.c[i] = a.c[idx[i]];
		return r;
	}
	case N_UNARY: {
		val a = eval(n->a);
		if (n->op[0] == '+')
			return to_float(a, n->loc);
		if (n->op[0] == '-' && is_mat(&a))
			return mat_each(O_MUL, a, vconst(-1, 1), 0, n->loc);
		if (n->op[0] == '-') {
			val r = binop(O_ADD, a, vconst(0, a.n), 1, n->loc);
			r.isint = a.isint;
			return r;
		}
		if (n->op[0] == '!') {
			a = to_bool(a, n->loc);
			for (int i = 0; i < a.n; i++)
				a.c[i].cn = c_not(a.c[i].cn, n->loc);
			return a;
		}
		vcg_error(n->loc, "'%s' (bitwise operators) is not supported", n->op);
	}
	case N_BIN: {
		const char *op = n->op;
		if (!strcmp(op, "+") || !strcmp(op, "-") || !strcmp(op, "*") || !strcmp(op, "/")) {
			val a = eval(n->a), b = eval(n->b);
			return arith(op[0], a, b, n->loc);
		}
		if (!strcmp(op, "%") || !strcmp(op, "&") || !strcmp(op, "<<") || !strcmp(op, ">>")) {
			val a = eval(n->a), b = eval(n->b);
			return whole_op(op[0], a, b, n->loc);
		}
		if (cmp_code(op) >= 0) {
			val b = eval(n->b), a = eval(n->a);
			return vcmp(cmp_code(op), a, b, n->loc);
		}
		if (!strcmp(op, "&&") || !strcmp(op, "||")) {
			/* both sides are evaluated (nothing in the language has side
			 * effects), and the result is a condition */
			val a = to_bool(eval(n->a), n->loc), b = to_bool(eval(n->b), n->loc);
			int k = a.n > b.n ? a.n : b.n;
			a = bool_bcast(a, k, n->loc);
			b = bool_bcast(b, k, n->loc);
			for (int i = 0; i < k; i++)
				a.c[i].cn = op[0] == '&' ? c_and(a.c[i].cn, b.c[i].cn, n->loc) : c_or(a.c[i].cn, b.c[i].cn, n->loc);
			return a;
		}
		vcg_error(n->loc, "operator '%s' is not supported", op);
	}
	case N_CALL:
		return call(n);
	case N_COND: {
		val c = to_bool(eval(n->a), n->loc);
		int known = 1;
		for (int i = 0; i < c.n; i++)
			known &= c_is_const(c.c[i].cn) && c.c[i].cn == c.c[0].cn;
		if (known)
			return eval(c.c[0].cn == C_TRUE ? n->b : n->c);
		val no = eval(n->c), yes = eval(n->b);
		if (c.n == 1 && (no.agg || yes.agg || no.mat1 || yes.mat1))
			return vmerge(c.c[0].cn, yes, no, n->loc);
		return vsel(c, yes, no, n->loc);
	}
	case N_INDEX: {
		val a = eval(n->a), k = eval(n->b);
		if (a.ty == TY_SAMPLER2D || is_struct(&a))
			vcg_error(n->loc, "indexing is only supported on arrays, vectors and matrices");
		if (runs_index(&k)) {
			k = to_float(k, n->loc);
			return a.mat1 && G.b[a.mat1 - 1].isarr ? index_uniform(&a, k, n->loc) : choose(&a, k, n->loc);
		}
		int i = index_of(&a, k, n->loc);
		if (a.mat1 || a.agg)
			return part(&a, i, n->loc);
		val r = a;
		r.n = 1;
		r.c[0] = a.c[i];
		return r;
	}
	default:
		vcg_error(n->loc, "not an expression");
	}
}

static val arg(const vcg_node *n, int i)
{
	val v = eval(n->list[i]);
	if (v.ty == TY_SAMPLER2D)
		vcg_error(n->list[i]->loc, "a sampler can only be passed to tex2D");
	no_matrix(&v, n->list[i]->loc);
	return to_float(v, n->list[i]->loc);
}

static void nargs(const vcg_node *n, int k)
{
	if (n->nlist != k)
		vcg_error(n->loc, "%s takes %d argument%s", n->name, k, k == 1 ? "" : "s");
}

/* A texture read in the code (smp2d, smp3d for a cube map): c has the
 * coordinate, lod the mip level (mode 2) or what is added to it (mode 1). */
static val dep_read(const vcg_node *n, int smp, val c, int mode, val lod)
{
	if (G.is_vertex)
		vcg_error(n->loc, "texture reads in vertex shaders are not supported");
	for (int i = 0; i < G.nops; i++) {
		const irop *o = &G.ops[i];
		if (o->op == O_SMP && o->smp == smp && o->off == mode && same_val(&o->s[0], &c) &&
		    (!mode || same_val(&o->s[1], &lod)))
			return vbase(o->dst);
	}
	char name[16];
	int count = 0;
	for (int i = 0; i < G.nb; i++)
		count += G.b[i].kind == B_DTEX;
	snprintf(name, sizeof(name), "_dtex%d", count);
	int t = new_base(B_DTEX, 4, name, n->loc);
	irop *o = add_op(O_SMP, t, 0xf, n->loc);
	o->s[0] = c;
	o->off = mode;
	if (mode)
		o->s[1] = lod;
	o->smp = smp;
	return vbase(t);
}

/* tex2Dlod, tex2Dbias, texCUBE, texCUBElod, texCUBEbias. The level is the
 * coordinate's fourth component. */
static val tex_level(const vcg_node *n)
{
	const char *f = n->name;
	int cube = f[3] == 'C', mode = !f[cube ? 7 : 5] ? 0 : strstr(f, "bias") ? 1 : 2;
	nargs(n, 2);
	val s = eval(n->list[0]), c = arg(n, 1), lod = c;
	if (s.ty != TY_SAMPLER2D || G.smp[s.sampler].cube != cube)
		vcg_error(n->loc, "the first argument of %s must be a %s", f, cube ? "samplerCUBE" : "sampler2D");
	if (c.n < (mode ? 4 : 3))
		vcg_error(n->loc, "%s needs a %d-component coordinate", f, mode ? 4 : 3);
	lod.n = 1;
	lod.c[0] = c.c[3];
	c.n = cube ? 3 : 2;
	return dep_read(n, s.sampler, c, mode, lod);
}

static val tex2d(const vcg_node *n)
{
	nargs(n, 2);
	val s = eval(n->list[0]), uv = eval(n->list[1]);
	if (!strcmp(n->name, "tex2Dproj")) {
		/* divided by the last component */
		no_matrix(&uv, n->loc);
		uv = to_float(uv, n->loc);
		if (uv.n < 3)
			vcg_error(n->loc, "tex2Dproj needs a coordinate of 3 or 4 components");
		val w = uv;
		w.n = 1;
		w.c[0] = uv.c[uv.n - 1];
		uv.n = 2;
		uv = vdiv(uv, w, n->loc);
	}
	if (s.ty != TY_SAMPLER2D)
		vcg_error(n->loc, "the first argument of tex2D must be a sampler2D");
	if (G.smp[s.sampler].cube)
		vcg_error(n->loc, "tex2D needs a sampler2D, not a samplerCUBE");
	if (uv.ty == TY_SAMPLER2D || uv.n < 2)
		vcg_error(n->loc, "tex2D needs a 2-component coordinate");
	uv = to_float(uv, n->loc);
	int b = uv.c[0].base;
	/* A coordinate that is an unmodified iterated texcoord becomes a hardware
	 * pre-fetch before the program runs (Sony). Anything else is a dependent
	 * read: smp2d in the code (Sony: FXAA, sharp bilinear, xBR). */
	if (b < 0 || G.b[b].kind != B_INPUT || strncmp(G.b[b].sem, "texcoord", 8) != 0 || uv.c[0].ch != 0 ||
	    uv.c[1].base != b || uv.c[1].ch != 1) {
		uv.n = 2;
		return dep_read(n, s.sampler, uv, 0, uv);
	}
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_TEXEL && G.b[i].sampler == s.sampler && G.b[i].coord == b)
			return vbase(i);
	char name[16];
	int count = 0;
	for (int i = 0; i < G.nb; i++)
		count += G.b[i].kind == B_TEXEL;
	snprintf(name, sizeof(name), "_texel%d", count);
	int t = new_base(B_TEXEL, 4, name, n->loc);
	G.b[t].sampler = s.sampler;
	G.b[t].coord = b;
	return vbase(t);
}

static val fold_returns(int first, vcg_type ty, vcg_loc loc, const char *fname);

/* atan2(y, x). The smaller of |x| and |y| over the larger is from 0 to 1,
 * where a polynomial gives the angle; which was larger and the signs then
 * place it in the circle. */
/* a + b, or a - b with neg, of values without their signs: one mad2 when both
 * are worked out by the shader (fold_ops puts the signs' removal in it) */
static val abs_sum(val a, val b, int neg, vcg_loc loc)
{
	if (all_const(&a) || all_const(&b) || G.is_vertex)
		return neg ? binop(O_ADD, b, a, 1, loc) : binop(O_ADD, a, b, 0, loc);
	val r = vbase(new_base(B_TEMP, a.n, NULL, loc));
	irop *o = add_op(O_MAD, r.c[0].base, (1u << a.n) - 1, loc);
	o->s[0] = a;
	o->s[1] = vconst(1, a.n);
	o->s[2] = b;
	o->neg2 = neg;
	return r;
}

/* Pixel shaders. With t = (|x| - |y|) / (|x| + |y|), from -1 to 1, the angle in
 * the first quarter is pi/4 - atan(t); the signs of x and y move it to its
 * own. (Sony's compiler does the same with two constants for atan, to 0.01.
 * These five are right to 0.00002.) The polynomial gives a millionth less than
 * pi/4 at 1: an angle just above 0 must not come out below it, or a shader
 * that takes frac() of it gets almost 1. */
static val vatan2_pixel(val y, val x, vcg_loc loc)
{
	int k = y.n;
	/* never 0, so that atan2(0, 0) is 0 */
	val zero = vconst(0, 1), ax = binop(O_MAX, binop(O_MAX, x, x, 1, loc), vconst(1e-30f, k), 0, loc);
	val ay = binop(O_MAX, y, y, 1, loc);
	val t = vdiv(abs_sum(ax, ay, 1, loc), abs_sum(ax, ay, 0, loc), loc), t2 = binop(O_MUL, t, t, 0, loc);
	static const float c[] = { 0.999854326f, -0.33010596f, 0.179306746f, -0.0838418454f, 0.0201838966f };
	val p = vconst(c[4], k);
	for (int i = 3; i >= 0; i--)
		p = binop(O_ADD, binop(O_MUL, p, t2, 0, loc), vconst(c[i], k), 0, loc);
	val a = binop(O_ADD, binop(O_MUL, p, t, 0, loc), vconst(0.785398163f, k), 1, loc);
	a = vsel(vcmp(CMP_LT, x, zero, loc), binop(O_ADD, a, vconst(3.14159265f, k), 1, loc), a, loc);
	return vsel(vcmp(CMP_LT, y, zero, loc), binop(O_ADD, a, vconst(0, k), 1, loc), a, loc);
}

/* Pixel shaders: acos(v), or asin(v). acos(a) is sqrt(1 - a) times a
 * polynomial for a from 0 to 1, and pi minus that on the other side of 0.
 * Right to 0.000006. The first constant is pi/2 to the bit, so that asin(0)
 * is 0. Values outside -1 to 1 count as the nearest one inside. */
static val vacos_pixel(val v, int want_asin, vcg_loc loc)
{
	int k = v.n;
	static const float c[] = { 1.57079637f, -0.21436654f, 0.0860212669f, -0.0382241458f, 0.0100441407f };
	val a = binop(O_MAX, v, v, 1, loc);
	val p = vconst(c[4], k);
	for (int i = 3; i >= 0; i--)
		p = binop(O_ADD, binop(O_MUL, p, a, 0, loc), vconst(c[i], k), 0, loc);
	/* as sqrt() does it: exactly 0 for 0, so that acos(1) is 0 and frac() of
	 * its negative isn't almost 1 */
	val d = binop(O_MAX, binop(O_ADD, a, vconst(1, k), 1, loc), vconst(0, k), 0, loc);
	d = vunary(O_RCP, vunary(O_RSQ, d, loc), loc);
	val r = binop(O_MUL, p, d, 0, loc);
	if (want_asin)
		r = binop(O_ADD, r, vconst(c[0], k), 1, loc);
	val other = binop(O_ADD, r, vconst(want_asin ? 0 : 3.14159265f, k), 1, loc);
	return vsel(vcmp(CMP_LT, v, vconst(0, 1), loc), other, r, loc);
}

static val vatan2(val y, val x, vcg_loc loc)
{
	int k = y.n;
	if (!G.is_vertex && !(all_const(&y) && all_const(&x)))
		return vatan2_pixel(y, x, loc);
	val zero = vconst(0, 1), ax = binop(O_MAX, x, x, 1, loc), ay = binop(O_MAX, y, y, 1, loc);
	val big = binop(O_MAX, binop(O_MAX, ax, ay, 0, loc), vconst(1e-30f, k), 0, loc), small = binop(O_MIN, ax, ay, 0, loc);
	val q = vdiv(small, big, loc), q2 = binop(O_MUL, q, q, 0, loc);
	static const float c[] = { 0.999996112f, -0.33317368f, 0.198078154f, -0.132333416f, 0.0796236637f, -0.0336042135f, 0.00681179107f };
	int nc = (int)(sizeof(c) / sizeof(c[0]));
	val p = vconst(c[nc - 1], k);
	for (int i = nc - 2; i >= 0; i--)
		p = binop(O_ADD, binop(O_MUL, p, q2, 0, loc), vconst(c[i], k), 0, loc);
	p = binop(O_MUL, p, q, 0, loc);
	val c1 = vcmp(CMP_GT, ay, ax, loc), other = binop(O_ADD, p, vconst(1.57079633f, k), 1, loc);
	p = vsel(c1, other, p, loc);
	c1 = vcmp(CMP_LT, x, zero, loc);
	other = binop(O_ADD, p, vconst(3.14159265f, k), 1, loc);
	p = vsel(c1, other, p, loc);
	c1 = vcmp(CMP_LT, y, zero, loc);
	other = binop(O_ADD, p, vconst(0, k), 1, loc);
	return vsel(c1, other, p, loc);
}

/* ---- places a value can be written to ---- */

typedef struct {
	int lanes; /* 1: idx[0..len) of a vector, else part i */
	int i, idx[4], len;
	int run;   /* part (or lane, when lanes is set) k, known when it runs */
	val k;
} step;

typedef struct place {
	int v;     /* G.vars index */
	step s[8];
	int n;
} place;

static val get_place(const place *p)
{
	val v = G.vars[p->v].v;
	for (int k = 0; k < p->n; k++) {
		const step *s = &p->s[k];
		if (s->run) {
			v = choose(&v, s->k, (vcg_loc){ "?", 0 });
			continue;
		}
		if (!s->lanes) {
			v = part(&v, s->i, (vcg_loc){ "?", 0 });
			continue;
		}
		val r = v;
		r.n = s->len;
		for (int i = 0; i < s->len; i++)
			r.c[i] = v.c[s->idx[i]];
		v = r;
	}
	return v;
}

static void find_place(const vcg_node *n, place *p)
{
	if (n->kind == N_IDENT) {
		var *x = find_var(n->name);
		if (!x)
			vcg_error(n->loc, "%s is not a local variable (uniforms and inputs are read-only)", n->name);
		p->v = (int)(x - G.vars);
		p->n = 0;
		return;
	}
	if (n->kind != N_SWZ && n->kind != N_INDEX)
		vcg_error(n->loc, "can only assign to a variable or a part of one");
	find_place(n->a, p);
	val v = get_place(p);
	step s;
	memset(&s, 0, sizeof(s));
	if (n->kind == N_INDEX) {
		val k = eval(n->b);
		if (runs_index(&k)) {
			if (p->n && p->s[p->n - 1].lanes)
				vcg_error(n->loc, "can't write to a component of a swizzle that is known only when the shader runs");
			s.run = 1;
			s.k = to_float(k, n->loc);
			if (p->n == 8)
				vcg_error(n->loc, "too many parts of parts");
			p->s[p->n++] = s;
			return;
		}
		s.i = index_of(&v, k, n->loc);
		if (!v.agg && !v.mat1) {
			s.lanes = s.len = 1;
			s.idx[0] = s.i;
		}
	} else if (is_struct(&v))
		s.i = member_index(&v, n->name, n->loc);
	else {
		no_matrix(&v, n->loc);
		if (v.ty == TY_SAMPLER2D)
			vcg_error(n->loc, "can't assign to a sampler");
		s.lanes = 1;
		parse_swz(n->name, v.n, s.idx, &s.len, n->loc);
		for (int i = 0; i < s.len; i++)
			for (int j = 0; j < i; j++)
				if (s.idx[i] == s.idx[j])
					vcg_error(n->loc, "a write mask can't name a component twice");
	}
	if (s.lanes && p->n && p->s[p->n - 1].lanes) { /* v.xyz.y, v.zw[1] */
		step *q = &p->s[p->n - 1];
		int o[4];
		for (int i = 0; i < s.len; i++)
			o[i] = q->idx[s.idx[i]];
		memcpy(q->idx, o, sizeof(o));
		q->len = s.len;
		return;
	}
	if (p->n == 8)
		vcg_error(n->loc, "too many parts of parts");
	p->s[p->n++] = s;
}

static val put(val v, const place *p, int k, val r, vcg_loc loc)
{
	if (k == p->n)
		return r;
	const step *s = &p->s[k];
	if (s->run) {
		/* every element: changed if it is the one, else as it was */
		int n = v.agg || v.mat1 ? count(&v) : v.n;
		for (int i = 0; i < n; i++) {
			val e = v.agg || v.mat1 ? part(&v, i, loc) : lane_of(&v, i);
			int from = i ? vcmp(CMP_GE, s->k, vconst((float)i, 1), loc).c[0].cn : C_TRUE;
			int to = i < n - 1 ? vcmp(CMP_LT, s->k, vconst((float)i + 1, 1), loc).c[0].cn : C_TRUE;
			val x = vmerge(c_and(from, to, loc), put(e, p, k + 1, r, loc), e, loc);
			if (v.agg || v.mat1)
				v = with_part(v, i, x, loc);
			else
				v.c[i] = x.c[0];
		}
		return v;
	}
	if (!s->lanes) {
		val x = put(part(&v, s->i, loc), p, k + 1, r, loc);
		return with_part(v, s->i, x, loc);
	}
	for (int i = 0; i < s->len; i++)
		v.c[s->idx[i]] = r.c[i];
	return v;
}

/* r as a value of the same shape as cur */
static val like(const val *cur, val r, vcg_loc loc)
{
	if (cur->ty == TY_VOID)
		no_matrix(cur, loc);
	if (cur->ty == TY_SAMPLER2D || r.ty == TY_SAMPLER2D)
		vcg_error(loc, "can't assign a sampler");
	vcg_type ty;
	memset(&ty, 0, sizeof(ty));
	ty.base = cur->ty == TY_BOOL ? TY_BOOL : cur->isint ? TY_INT : TY_FLOAT;
	ty.n = cur->n;
	if (is_struct(cur)) {
		ty.base = TY_STRUCT;
		ty.sidx = G.ag[cur->agg - 1].sidx;
	} else if (is_mat(cur)) {
		ty.rows = count(cur);
		ty.n = columns(cur);
	} else if (is_arr(cur)) {
		if (!is_arr(&r) || count(&r) != count(cur))
			vcg_error(loc, "an array can only be set from one of the same size");
		return r;
	}
	return conv(r, ty, loc);
}

static void write_place(const place *p, val r, vcg_loc loc)
{
	var *x = &G.vars[p->v];
	if (x->esc) {
		/* pixels that have returned keep what they had */
		int c = x->global ? c_and(G.callalive, G.alive, loc) : G.alive;
		if (c == C_FALSE)
			return;
		if (c != C_TRUE)
			r = vmerge(c, r, get_place(p), loc);
	}
	uint64_t m = ~(uint64_t)0;
	if (p->n) {
		const step *s = &p->s[0], *l = &p->s[p->n - 1];
		unsigned lanes = 0xf;
		for (int i = 0; i < p->n; i++)
			if (p->s[i].run)
				s = NULL; /* any of it */
		if (l->lanes)
			for (int i = lanes = 0; i < l->len; i++)
				lanes |= 1u << l->idx[i];
		m = !s ? ~(uint64_t)0 : s->lanes ? lanes : p->n <= 2 && is_struct(&x->v) ? (uint64_t)lanes << (4 * s->i)
		                                                    : (uint64_t)0xf << (4 * (s->i & 15));
	}
	x->wmask |= m;
	x->v = put(x->v, p, 0, r, loc);
}

/* given: the arguments' values if they are worked out already, else NULL */
static val inline_call(const vcg_func *f, const vcg_node *n, const val *given)
{
	val args[VCG_MAXPARAMS];
	if (n->nlist != f->nparams)
		vcg_error(n->loc, "%s takes %d arguments", f->name, f->nparams);
	if (++G.depth > 32)
		vcg_error(n->loc, "functions nested too deep (recursion is not allowed)");
	if (!G.outs)
		G.outs = vcg_alloc(sizeof(place) * 34 * 24);
	place *outs = G.outs + G.depth * 24;
	for (int i = 0; i < f->nparams; i++) {
		const vcg_param *p = &f->params[i];
		if (p->is_out) {
			find_place(n->list[i], &outs[i]);
			args[i] = p->is_in ? conv(get_place(&outs[i]), p->type, n->list[i]->loc) : zero_val(p->type, p->loc);
			continue;
		}
		args[i] = given ? given[i] : eval(n->list[i]);
		if (p->type.base == TY_SAMPLER2D && !p->type.arr && args[i].ty != TY_SAMPLER2D)
			vcg_error(n->list[i]->loc, "argument %d of %s must be a sampler", i + 1, f->name);
		args[i] = conv(args[i], p->type, n->list[i]->loc);
	}
	int save_scope = G.scope, save_n = G.nvars, save_ca = G.callalive;
	int sp = G.path, sa = G.alive, sc = G.callpath, first = G.nrets, sl = G.inloop;
	G.scope = G.nvars;
	for (int i = 0; i < f->nparams; i++) {
		set_var(f->params[i].name, args[i], f->params[i].loc);
		G.vars[G.nvars - 1].esc = f->params[i].is_out;
	}
	int base_var = G.scope;
	G.callpath = c_and(sc, c_and(sp, sa, n->loc), n->loc);
	G.callalive = c_and(save_ca, sa, n->loc);
	G.path = G.alive = C_TRUE;
	G.returned = 0;
	G.inloop = 0;
	const vcg_func *caller = G.fn;
	G.fn = f;
	exec(f->body);
	G.fn = caller;
	val r;
	if (f->ret.base == TY_VOID) {
		char why[100];
		snprintf(why, sizeof(why), "%s returns nothing", f->name);
		r = bad_val(why);
	} else
		r = fold_returns(first, f->ret, f->loc, f->name);
	for (int i = 0; i < f->nparams; i++)
		args[i] = G.vars[base_var + i].v;
	G.nrets = first;
	G.returned = 0;
	G.path = sp;
	G.alive = sa;
	G.callpath = sc;
	G.callalive = save_ca;
	G.inloop = sl;
	G.scope = save_scope;
	G.nvars = save_n;
	for (int i = 0; i < f->nparams; i++)
		if (f->params[i].is_out) {
			val cur = get_place(&outs[i]);
			write_place(&outs[i], like(&cur, args[i], n->loc), n->loc);
		}
	G.depth--;
	return f->ret.base == TY_VOID ? r : conv(r, f->ret, n->loc);
}

/* How far v is from a parameter of type ty: 0 the same, -1 it can't be. */
static int distance_to(const val *v, vcg_type ty)
{
	int parts = type_parts(ty);
	if (v->ty == TY_VOID)
		return -1;
	if (parts) {
		int same = ty.arr ? is_arr(v) && count(v) == ty.arr
		         : ty.base == TY_STRUCT ? is_struct(v) && G.ag[v->agg - 1].sidx == ty.sidx
		                                : is_mat(v) && count(v) == ty.rows && columns(v) == ty.n;
		return same ? 0 : -1;
	}
	if (v->agg || v->mat1 || (v->ty == TY_SAMPLER2D) != (ty.base == TY_SAMPLER2D))
		return -1;
	if (v->ty == TY_SAMPLER2D)
		return G.smp[v->sampler].cube == ty.cube ? 0 : -1;
	int d = v->n == ty.n ? 0 : v->n == 1 ? 8 : v->n > ty.n ? 32 : -1;
	if (d < 0)
		return d;
	int kv = v->ty == TY_BOOL ? 0 : v->isint ? 1 : 2, kt = ty.base == TY_BOOL ? 0 : ty.base == TY_INT ? 1 : 2;
	return d + (kv > kt ? kv - kt + 2 : kt - kv);
}

/* The shader's own functions named as the call: the only one that takes as
 * many arguments, or the one whose parameters are closest to them. Returns 0
 * if there is none. */
static int own_function(const vcg_node *n, val *out)
{
	const vcg_func *f[64];
	int nf = 0;
	for (int i = 0; i < G.u->nfuncs; i++)
		if (!strcmp(G.u->funcs[i].name, n->name) && G.u->funcs[i].nparams == n->nlist)
		{
			if (nf < 64)
				f[nf++] = &G.u->funcs[i];
			else
				vcg_error(n->loc, "too many functions named %s", n->name);
		}
	if (!nf)
		return 0;
	if (nf == 1) {
		*out = inline_call(f[0], n, NULL);
		return 1;
	}
	val v[VCG_MAXPARAMS];
	const vcg_func *best = NULL;
	int bestd = 0;
	for (int i = 0; i < n->nlist; i++)
		v[i] = eval(n->list[i]);
	for (int k = 0; k < nf; k++) {
		int d = 0;
		for (int i = 0; i < n->nlist && d >= 0; i++) {
			int e = distance_to(&v[i], f[k]->params[i].type);
			d = e < 0 ? -1 : d + e;
		}
		if (d >= 0 && (!best || d < bestd)) {
			best = f[k];
			bestd = d;
		}
	}
	if (!best)
		vcg_error(n->loc, "no function %s takes these arguments", n->name);
	*out = inline_call(best, n, v);
	return 1;
}

static val call(const vcg_node *n)
{
	const char *f = n->name;
	val own;
	if (!n->is_ctor && own_function(n, &own))
		return own;
	if (n->is_ctor) {
		vcg_type ty = n->type;
		if (ty.base == TY_SAMPLER2D || ty.base == TY_SAMPLER_OTHER || ty.base == TY_VOID)
			vcg_error(n->loc, "can't construct a %s here", f);
		if (ty.rows || ty.base == TY_STRUCT) {
			if (n->nlist == 1)
				return conv(eval(n->list[0]), ty, n->loc);
			if (ty.base == TY_STRUCT)
				vcg_error(n->loc, "can't construct a %s here", f);
			vcg_node l = *n; /* float2x2(a, b, c, d): the rows one after another */
			l.kind = N_LIST;
			if (n->nlist == ty.rows) {
				val r = new_agg(A_MATRIX, 0, ty.rows);
				vcg_type row = member_type(ty, 0);
				for (int i = 0; i < ty.rows; i++) {
					val x = eval(n->list[i]);
					if (!x.mat1 && !x.agg && x.n != ty.n)
						vcg_error(n->list[i]->loc, "row %d has %d components, not %d", i, x.n, ty.n);
					G.ag[r.agg - 1].m[i] = conv(x, row, n->loc);
				}
				return r;
			}
			return init_val(&l, ty);
		}
		if (ty.base == TY_BOOL) {
			val r = vbool(C_FALSE, ty.n);
			int k = 0;
			for (int i = 0; i < n->nlist; i++) {
				val v = to_bool(eval(n->list[i]), n->list[i]->loc);
				if (n->nlist == 1 && v.n == 1)
					return bool_bcast(v, ty.n, n->loc);
				for (int j = 0; j < v.n && k < ty.n; j++)
					r.c[k++] = v.c[j];
			}
			if (k != ty.n)
				vcg_error(n->loc, "%s needs %d components, got %d", f, ty.n, k);
			return r;
		}
		if (ty.base == TY_INT) {
			val r = vconst(0, ty.n);
			int k = 0;
			for (int i = 0; i < n->nlist; i++) {
				val v = vtrunc(arg(n, i), n->loc);
				if (n->nlist == 1 && (v.n == 1 || v.n >= ty.n)) {
					v = bcast(v, ty.n, n->loc);
					v.isint = 1;
					return v;
				}
				for (int j = 0; j < v.n; j++, k++)
					if (k < ty.n)
						r.c[k] = v.c[j];
			}
			if (k != ty.n)
				vcg_error(n->loc, "%s needs %d components, got %d", f, ty.n, k);
			r.isint = 1;
			return r;
		}
		if (n->nlist == 1) {
			val v = arg(n, 0);
			v.isint = 0;
			if (v.n == 1 || v.n >= ty.n)
				return bcast(v, ty.n, n->loc);
		}
		val r = vconst(0, ty.n);
		int k = 0;
		for (int i = 0; i < n->nlist; i++) {
			val v = arg(n, i);
			for (int j = 0; j < v.n; j++) {
				if (k == ty.n)
					vcg_error(n->loc, "too many components for %s", f);
				r.c[k++] = v.c[j];
			}
		}
		if (k != ty.n)
			vcg_error(n->loc, "%s needs %d components, got %d", f, ty.n, k);
		return r;
	}
	if (!strcmp(f, "tex2Dlod") || !strcmp(f, "tex2Dbias") || !strcmp(f, "texCUBE") || !strcmp(f, "texCUBElod") ||
	    !strcmp(f, "texCUBEbias"))
		return tex_level(n);
	if (!strcmp(f, "tex2D") || !strcmp(f, "tex2Dproj"))
		return tex2d(n);
	if (!strcmp(f, "min") || !strcmp(f, "max")) {
		nargs(n, 2);
		val b = arg(n, 1), a = arg(n, 0);
		return binop(f[1] == 'i' ? O_MIN : O_MAX, a, b, 0, n->loc);
	}
	if (!strcmp(f, "saturate")) {
		nargs(n, 1);
		val v = arg(n, 0);
		return limit(v, vconst(0, v.n), vconst(1, v.n), n->loc);
	}
	if (!strcmp(f, "clamp")) {
		nargs(n, 3);
		val low = arg(n, 1), v = arg(n, 0);
		return limit(v, low, arg(n, 2), n->loc);
	}
	if (!strcmp(f, "mul")) {
		nargs(n, 2);
		val a = eval(n->list[0]), b = eval(n->list[1]);
		if (a.ty == TY_SAMPLER2D || b.ty == TY_SAMPLER2D)
			vcg_error(n->loc, "a sampler can only be passed to tex2D");
		int am = is_mat(&a), bm = is_mat(&b);
		if (!am)
			no_matrix(&a, n->loc);
		if (!bm)
			no_matrix(&b, n->loc);
		if (am && bm) {
			if (columns(&a) != count(&b))
				vcg_error(n->loc, "mul(matrix, matrix): the first has %d columns and the second %d rows", columns(&a),
				          count(&b));
			int R = count(&a);
			val r = new_agg(A_MATRIX, 0, R);
			for (int i = 0; i < R; i++) {
				val row = part(&a, i, n->loc);
				val x = row_sum(&row, &b, n->loc);
				G.ag[r.agg - 1].m[i] = x;
			}
			return r;
		}
		if (!am && !bm) { /* Cg: a dot product, or a scalar times anything */
			a = to_float(a, n->loc);
			b = to_float(b, n->loc);
			return a.n == 1 || b.n == 1 ? binop(O_MUL, a, b, 0, n->loc) : vdot(a, b, n->loc);
		}
		if ((am ? b.n : a.n) == 1)
			return mat_each(O_MUL, a, b, 0, n->loc);
		if (am && a.mat1)
			return mul_mv(a.mat1 - 1, b, n->loc);
		if (bm && b.mat1)
			return mul_vm(a, b.mat1 - 1, n->loc);
		if (am) {
			int R = count(&a);
			if (b.n != columns(&a))
				vcg_error(n->loc, "mul(matrix, vector): the matrix has %d columns and the vector %d components",
				          columns(&a), b.n);
			val r = vconst(0, R);
			for (int i = 0; i < R; i++) {
				val d = vdot(part(&a, i, n->loc), b, n->loc);
				r.c[i] = d.c[0];
			}
			return r;
		}
		if (a.n != count(&b))
			vcg_error(n->loc, "mul(vector, matrix): the vector has %d components and the matrix %d rows", a.n,
			          count(&b));
		return row_sum(&a, &b, n->loc);
	}
	if (!strcmp(f, "transpose")) {
		nargs(n, 1);
		val a = eval(n->list[0]);
		if (!is_mat(&a))
			vcg_error(n->loc, "transpose() takes a matrix");
		int R = count(&a), C = columns(&a);
		val r = new_agg(A_MATRIX, 0, C);
		for (int j = 0; j < C; j++)
			G.ag[r.agg - 1].m[j] = vconst(0, R);
		for (int i = 0; i < R; i++) {
			val row = part(&a, i, n->loc);
			for (int j = 0; j < C; j++)
				G.ag[r.agg - 1].m[j].c[i] = row.c[j];
		}
		return r;
	}
	if (!strcmp(f, "dot")) {
		nargs(n, 2);
		val a = arg(n, 0), b = arg(n, 1);
		if (a.n == 1 || b.n == 1) {
			int k = a.n > b.n ? a.n : b.n;
			a = bcast(a, k, n->loc);
			b = bcast(b, k, n->loc);
		}
		if (a.n != b.n)
			vcg_error(n->loc, "dot() of a %d- and a %d-component value", a.n, b.n);
		return vdot(a, b, n->loc);
	}
	if (!strcmp(f, "frac")) {
		nargs(n, 1);
		return vfrc(arg(n, 0), n->loc);
	}
	if (!strcmp(f, "ddx") || !strcmp(f, "ddy")) {
		nargs(n, 1);
		return vderiv(f[2] == 'x' ? O_DSX : O_DSY, arg(n, 0), n->loc);
	}
	if (!strcmp(f, "fwidth")) {
		nargs(n, 1);
		val v = arg(n, 0);
		val sum = vconst(0, v.n);
		for (int op = O_DSX; op <= O_DSY; op++) {
			val d = vderiv(op, v, n->loc);
			val a = binop(O_MAX, d, d, 1, n->loc); /* abs */
			sum = op == O_DSX ? a : binop(O_ADD, sum, a, 0, n->loc);
		}
		return sum;
	}
	if (!strcmp(f, "floor")) {
		/* floor(x) = x - frac(x) */
		nargs(n, 1);
		val v = arg(n, 0);
		if (all_const(&v)) {
			for (int i = 0; i < v.n; i++)
				v.c[i].k = floorf(v.c[i].k);
			return v;
		}
		return binop(O_ADD, vfrc(v, n->loc), v, 1, n->loc);
	}
	if (!strcmp(f, "lerp")) {
		/* a + t * (b - a): a mad after the subtraction */
		nargs(n, 3);
		val a = arg(n, 0), b = arg(n, 1), t = arg(n, 2);
		val d = binop(O_ADD, a, b, 1, n->loc);
		return binop(O_ADD, binop(O_MUL, t, d, 0, n->loc), a, 0, n->loc);
	}
	if (!strcmp(f, "rsqrt") || !strcmp(f, "exp2") || !strcmp(f, "log2") || !strcmp(f, "rcp")) {
		nargs(n, 1);
		return vunary(f[0] == 'r' ? (f[1] == 's' ? O_RSQ : O_RCP) : f[0] == 'e' ? O_EXP : O_LOG, arg(n, 0), n->loc);
	}
	if (!strcmp(f, "sqrt")) {
		/* 1 / rsq(x): 0 for x = 0 (rsq gives infinity), as Cg's sqrt */
		nargs(n, 1);
		return vunary(O_RCP, vunary(O_RSQ, arg(n, 0), n->loc), n->loc);
	}
	if (!strcmp(f, "exp") || !strcmp(f, "log")) {
		/* the hardware's exp and log are base 2 (Sony: ClassiCube's fog
		 * multiplies by log2(e) before exp) */
		nargs(n, 1);
		val v = arg(n, 0);
		if (f[0] == 'e')
			return vunary(O_EXP, binop(O_MUL, v, vconst(1.44269504f, v.n), 0, n->loc), n->loc);
		v = vunary(O_LOG, v, n->loc);
		return binop(O_MUL, v, vconst(0.693147181f, v.n), 0, n->loc);
	}
	if (!strcmp(f, "pow")) {
		/* exp2(y * log2(|x|)), as Sony's compiler */
		nargs(n, 2);
		val x = arg(n, 0), y = arg(n, 1);
		int k = x.n > y.n ? x.n : y.n;
		if (all_const(&y) && all_equal_const(&y, 1.0f))
			return bcast(x, k, n->loc);
		if (all_const(&y) && all_equal_const(&y, 2.0f))
			return binop(O_MUL, x, x, 0, n->loc);
		return vunary(O_EXP, binop(O_MUL, y, vunary(O_LOGA, x, n->loc), 0, n->loc), n->loc);
	}
	if (!strcmp(f, "abs")) {
		/* max(-x, x): s1mod=1 negates src1 (hardware run 6) */
		nargs(n, 1);
		val v = arg(n, 0);
		return binop(O_MAX, v, v, 1, n->loc);
	}
	if (!strcmp(f, "normalize") || !strcmp(f, "length")) {
		nargs(n, 1);
		val v = arg(n, 0);
		if (f[0] == 'l' && v.n == 1)
			return binop(O_MAX, v, v, 1, n->loc);
		val s2 = vdot(v, v, n->loc);
		val rs = vunary(O_RSQ, s2, n->loc);
		if (f[0] == 'l')
			return vunary(O_RCP, rs, n->loc);
		return binop(O_MUL, v, rs, 0, n->loc);
	}
	if (!strcmp(f, "distance")) {
		nargs(n, 2);
		val a = arg(n, 0), b = arg(n, 1);
		val d = binop(O_ADD, b, a, 1, n->loc);
		val q = binop(O_MUL, d, d, 0, n->loc), s2 = q;
		s2.n = 1;
		for (int i = 1; i < q.n; i++) {
			val l = q;
			l.n = 1;
			l.c[0] = q.c[i];
			s2 = binop(O_ADD, s2, l, 0, n->loc);
		}
		return vunary(O_RCP, vunary(O_RSQ, s2, n->loc), n->loc);
	}
	if (!strcmp(f, "step")) {
		/* step(edge, x): 1 where x >= edge */
		nargs(n, 2);
		val edge = arg(n, 0), x = arg(n, 1);
		return to_float(vcmp(CMP_GE, x, edge, n->loc), n->loc);
	}
	if (!strcmp(f, "sign")) {
		nargs(n, 1);
		val v = arg(n, 0);
		val neg = vsel(vcmp(CMP_LT, v, vconst(0, 1), n->loc), vconst(-1, v.n), vconst(0, v.n), n->loc);
		return vsel(vcmp(CMP_GT, v, vconst(0, 1), n->loc), vconst(1, v.n), neg, n->loc);
	}
	if (!strcmp(f, "smoothstep")) {
		/* t = saturate((x - a) / (b - a)); t * t * (3 - 2t) */
		nargs(n, 3);
		val a = arg(n, 0), b = arg(n, 1), x = arg(n, 2);
		const irop *lo = made_by(&a), *hi = made_by(&b);
		val t;
		int c = -1; /* the operand of hi that is the middle */
		if (lo && hi && a.n == b.n && lo->op == O_ADD && lo->neg && hi->op == O_ADD && !hi->neg)
			for (int j = 0; j < 2 && c < 0; j++)
				if (same_val(&lo->s[1], &hi->s[j]) && same_val(&lo->s[0], &hi->s[1 - j]))
					c = j;
		if (c >= 0) {
			/* from m - w to m + w: (x - m) / 2w + 0.5. An infinite w gives
			 * the middle, where the long way has inf / inf and ends at 1 */
			val w = lo->s[0], m = lo->s[1], r;
			val d = binop(O_ADD, m, x, 1, n->loc);
			if (scaled_rcp(w, 2, &r, n->loc))
				d = binop(O_MUL, d, r, 0, n->loc);
			else
				d = binop(O_MUL, vdiv(d, w, n->loc), vconst(0.5f, w.n), 0, n->loc);
			t = binop(O_ADD, d, vconst(0.5f, d.n), 0, n->loc);
		} else {
			val range = binop(O_ADD, a, b, 1, n->loc);
			t = vdiv(binop(O_ADD, a, x, 1, n->loc), range, n->loc);
		}
		t = limit(t, vconst(0, t.n), vconst(1, t.n), n->loc);
		val k = binop(O_ADD, binop(O_MUL, t, vconst(-2, t.n), 0, n->loc), vconst(3, t.n), 0, n->loc);
		return binop(O_MUL, binop(O_MUL, t, t, 0, n->loc), k, 0, n->loc);
	}
	if (!strcmp(f, "ceil")) {
		/* -floor(-x) = x + frac(-x) */
		nargs(n, 1);
		val v = arg(n, 0);
		if (all_const(&v)) {
			for (int i = 0; i < v.n; i++)
				v.c[i].k = ceilf(v.c[i].k);
			return v;
		}
		return binop(O_ADD, v, vfrc(binop(O_ADD, v, vconst(0, v.n), 1, n->loc), n->loc), 0, n->loc);
	}
	if (!strcmp(f, "reflect")) {
		/* i - 2 dot(n, i) n */
		nargs(n, 2);
		val i = arg(n, 0), nn = arg(n, 1);
		if (i.n != nn.n)
			vcg_error(n->loc, "reflect() of a %d- and a %d-component value", i.n, nn.n);
		val p = binop(O_MUL, i, nn, 0, n->loc), d = p;
		d.n = 1;
		for (int k = 1; k < p.n; k++) {
			val l = p;
			l.n = 1;
			l.c[0] = p.c[k];
			d = binop(O_ADD, d, l, 0, n->loc);
		}
		d = binop(O_MUL, d, vconst(2, 1), 0, n->loc);
		return binop(O_ADD, binop(O_MUL, nn, d, 0, n->loc), i, 1, n->loc);
	}
	if (!strcmp(f, "cross")) {
		nargs(n, 2);
		val a = arg(n, 0), b = arg(n, 1);
		if (a.n != 3 || b.n != 3)
			vcg_error(n->loc, "cross() takes two 3-component values");
		val a1 = a, b1 = b, a2 = a, b2 = b;
		static const int p1[3] = { 1, 2, 0 }, p2[3] = { 2, 0, 1 };
		for (int k = 0; k < 3; k++) {
			a1.c[k] = a.c[p1[k]];
			b1.c[k] = b.c[p2[k]];
			a2.c[k] = a.c[p2[k]];
			b2.c[k] = b.c[p1[k]];
		}
		val p = binop(O_MUL, a1, b1, 0, n->loc), q = binop(O_MUL, a2, b2, 0, n->loc);
		return binop(O_ADD, q, p, 1, n->loc);
	}
	if (!strcmp(f, "any") || !strcmp(f, "all")) {
		nargs(n, 1);
		val v = to_bool(eval(n->list[0]), n->loc);
		int h = v.c[0].cn;
		for (int i = 1; i < v.n; i++)
			h = f[1] == 'n' ? c_or(h, v.c[i].cn, n->loc) : c_and(h, v.c[i].cn, n->loc);
		return vbool(h, 1);
	}
	for (int i = 0; i < G.u->nfuncs; i++)
		if (!strcmp(G.u->funcs[i].name, f))
			vcg_error(n->loc, "%s takes %d argument%s", f, G.u->funcs[i].nparams, G.u->funcs[i].nparams == 1 ? "" : "s");
	/* After the shader's own functions: shaders written before vcg had
	 * these may define them. */
	if (!strcmp(f, "sin") || !strcmp(f, "cos")) {
		nargs(n, 1);
		return vsin(arg(n, 0), f[0] == 'c', n->loc);
	}
	if (!strcmp(f, "tan")) {
		nargs(n, 1);
		val v = arg(n, 0);
		val s = vsin(v, 0, n->loc), c = vsin(v, 1, n->loc);
		return vdiv(s, c, n->loc);
	}
	if (!strcmp(f, "atan") || !strcmp(f, "atan2") || !strcmp(f, "asin") || !strcmp(f, "acos")) {
		nargs(n, f[4] == '2' ? 2 : 1);
		val y = arg(n, 0), x;
		int k = y.n;
		if (f[4] == '2') {
			x = arg(n, 1);
			k = x.n > k ? x.n : k;
			return vatan2(bcast(y, k, n->loc), bcast(x, k, n->loc), n->loc);
		}
		if (f[1] == 't')
			return vatan2(y, vconst(1, k), n->loc);
		if (!G.is_vertex && !all_const(&y))
			return vacos_pixel(y, f[1] == 's', n->loc);
		/* the other side of a triangle with a long side of 1 */
		val c = binop(O_MAX, binop(O_ADD, binop(O_MUL, y, y, 0, n->loc), vconst(1, k), 1, n->loc), vconst(0, k), 0,
		              n->loc);
		/* sqrt, with something above 0 to take the reciprocal of */
		c = binop(O_MUL, c, vunary(O_RSQ, binop(O_MAX, c, vconst(1e-12f, k), 0, n->loc), n->loc), 0, n->loc);
		return f[1] == 's' ? vatan2(y, c, n->loc) : vatan2(c, y, n->loc);
	}
	if (!strcmp(f, "fmod")) {
		/* x - y * trunc(x / y): the sign of x */
		nargs(n, 2);
		val x = arg(n, 0), y = arg(n, 1);
		int k = x.n > y.n ? x.n : y.n;
		x = bcast(x, k, n->loc);
		y = bcast(y, k, n->loc);
		x.isint = y.isint = 0;
		val q = vtrunc(vdiv(x, y, n->loc), n->loc);
		q.isint = 0;
		return binop(O_ADD, binop(O_MUL, y, q, 0, n->loc), x, 1, n->loc);
	}
	if (!strcmp(f, "trunc")) {
		nargs(n, 1);
		val v = arg(n, 0);
		v.isint = 0;
		v = vtrunc(v, n->loc);
		v.isint = 0;
		return v;
	}
	static const char *const later[] = {
		"bit_cast", "faceforward", "refract", "lit", "determinant",
	};
	for (unsigned i = 0; i < sizeof(later) / sizeof(later[0]); i++)
		if (!strcmp(f, later[i]))
			vcg_error(n->loc, "%s is not supported yet", f);
	vcg_error(n->loc, "unknown function %s", f);
}

static void assign(const vcg_node *n)
{
	place p;
	find_place(n->a, &p);
	val cur = get_place(&p);
	val r = eval(n->b);
	if (n->op[0] != '=') {
		if (cur.ty == TY_BOOL || (cur.agg && !is_mat(&cur)))
			vcg_error(n->loc, "%s needs a number on its left", n->op);
		r = arith(n->op[0], cur, r, n->loc);
	}
	write_place(&p, like(&cur, r, n->loc), n->loc);
}

/* The returns of the function being run, from index first: the value of
 * the first return whose condition holds (their conditions are relative to
 * the function's entry, and a later one can only be reached when the earlier
 * ones did not return). */
static val fold_returns(int first, vcg_type ty, vcg_loc loc, const char *fname)
{
	if (G.nrets == first) {
		if (G.returned)
			return zero_val(ty, loc); /* every way through it discards */
		vcg_error(loc, "%s ends without return", fname);
	}
	val v = G.rets[G.nrets - 1].v;
	for (int k = G.nrets - 2; k >= first; k--)
		v = vmerge(G.rets[k].c, G.rets[k].v, v, loc);
	return v;
}

static void do_return(val v, vcg_loc loc)
{
	if (G.nrets == 256)
		vcg_error(loc, "too many returns");
	G.rets[G.nrets].c = G.path;
	G.rets[G.nrets].v = v;
	G.nrets++;
	G.returned = 1;
}

/* if with a condition known only when the shader runs: both branches are
 * evaluated, and each variable they change gets the then-value where the
 * condition holds and the else-value elsewhere (predicated moves; Sony's
 * FXAA picks its result this way) */
static void exec_if(const vcg_node *n)
{
	val c = to_bool(eval(n->a), n->a->loc);
	if (c.n != 1)
		vcg_error(n->a->loc, "the condition of an if must be a single value (use any() or all())");
	int h = c.c[0].cn;
	if (c_is_const(h)) {
		if (h == C_TRUE)
			exec(n->b);
		else if (n->c)
			exec(n->c);
		return;
	}
	int nv = G.nvars, path0 = G.path, alive0 = G.alive, at, ae;
	var *save = malloc(sizeof(var) * (size_t)(nv ? nv : 1)), *thn = malloc(sizeof(var) * (size_t)(nv ? nv : 1));
	memcpy(save, G.vars, sizeof(var) * (size_t)nv);
	G.rtdepth++;
	G.path = c_and(path0, h, n->loc);
	G.returned = 0;
	exec(n->b);
	if (G.brk || G.cont)
		vcg_error(n->loc, "break or continue inside an if whose condition is known only when the shader runs: vcg "
		                  "unrolls loops, so only constant conditions can leave them");
	at = G.returned ? C_FALSE : G.alive;
	memcpy(thn, G.vars, sizeof(var) * (size_t)nv);
	memcpy(G.vars, save, sizeof(var) * (size_t)nv);
	G.nvars = nv;
	G.alive = alive0;
	G.returned = 0;
	G.path = c_and(path0, c_not(h, n->loc), n->loc);
	if (n->c)
		exec(n->c);
	if (G.brk || G.cont)
		vcg_error(n->loc, "break or continue inside an if whose condition is known only when the shader runs: vcg "
		                  "unrolls loops, so only constant conditions can leave them");
	ae = G.returned ? C_FALSE : G.alive;
	G.nvars = nv;
	G.rtdepth--;
	for (int i = 0; i < nv; i++) {
		G.vars[i].v = vmerge(h, thn[i].v, G.vars[i].v, n->loc);
		G.vars[i].wmask |= thn[i].wmask;
	}
	free(save);
	free(thn);
	G.path = path0;
	G.alive = c_sel(h, at, ae, n->loc);
	G.returned = G.alive == C_FALSE;
}

/* for, while and do: run at compile time, so the loop condition must be
 * known then; the body is unrolled */
static void exec_loop(const vcg_node *n)
{
	int save = G.nvars, sl = G.looprt;
	const vcg_node *cond = n->kind == N_FOR ? n->b : n->a, *body = n->kind == N_FOR ? n->d : n->b;
	if (n->kind == N_FOR && n->a)
		exec(n->a);
	G.inloop++;
	for (int it = 0;; it++) {
		if (it == 1024)
			vcg_error(n->loc, "the loop runs more than 1024 times (vcg unrolls loops)");
		if (cond && (n->kind != N_DO || it > 0)) {
			val c = to_bool(eval(cond), cond->loc);
			if (c.n != 1 || !c_is_const(c.c[0].cn))
				vcg_error(cond->loc, "the loop condition must be known when the shader is compiled (vcg unrolls "
				                     "loops, so the count must come from constants)");
			if (c.c[0].cn == C_FALSE)
				break;
		}
		G.brk = G.cont = 0;
		G.looprt = G.rtdepth;
		exec(body);
		int b = G.brk;
		G.brk = G.cont = 0;
		if (b || G.returned)
			break;
		if (n->kind == N_FOR && n->c)
			exec(n->c);
	}
	G.inloop--;
	G.looprt = sl;
	G.nvars = save;
}

static void exec(const vcg_node *n)
{
	if (G.returned || G.brk || G.cont)
		return;
	switch (n->kind) {
	case N_BLOCK: {
		int save = G.nvars;
		for (int i = 0; i < n->nlist && !G.returned && !G.brk && !G.cont; i++)
			exec(n->list[i]);
		G.nvars = save;
		return;
	}
	case N_DECL:
		for (const vcg_node *d = n; d; d = d->next) {
			vcg_type ty = d->type;
			val v;
			if (ty.base == TY_SAMPLER_OTHER || ty.base == TY_VOID)
				vcg_error(d->loc, "local %s: type not supported", d->name);
			if (ty.base == TY_SAMPLER2D) {
				if (!d->a)
					vcg_error(d->loc, "sampler %s needs a value", d->name);
				v = eval(d->a);
				if (v.ty != TY_SAMPLER2D)
					vcg_error(d->loc, "%s must be set from a sampler", d->name);
			} else
				v = d->a ? init_val(d->a, ty) : zero_val(ty, d->loc);
			set_var(d->name, v, d->loc);
		}
		return;
	case N_ASSIGN:
		assign(n);
		return;
	case N_RETURN:
		if (!n->a) {
			if (G.fn->ret.base != TY_VOID)
				vcg_error(n->loc, "return needs a value");
			G.returned = 1;
			return;
		}
		if (G.fn->ret.base == TY_VOID)
			vcg_error(n->loc, "%s returns nothing, so its return can't have a value", G.fn->name);
		do_return(eval(n->a), n->loc);
		return;
	case N_EXPR:
		(void)eval(n->a);
		return;
	case N_IF:
		exec_if(n);
		return;
	case N_FOR:
	case N_WHILE:
	case N_DO:
		exec_loop(n);
		return;
	case N_BREAK:
	case N_CONTINUE:
		if (!G.inloop)
			vcg_error(n->loc, "%s outside a loop", n->kind == N_BREAK ? "break" : "continue");
		if (G.rtdepth > G.looprt)
			vcg_error(n->loc, "break or continue inside an if whose condition is known only when the shader runs: "
			                  "vcg unrolls loops, so only constant conditions can leave them");
		if (n->kind == N_BREAK)
			G.brk = 1;
		else
			G.cont = 1;
		return;
	case N_DISCARD:
		if (G.is_vertex)
			vcg_error(n->loc, "discard is only allowed in fragment shaders");
		G.killc = c_or(G.killc, c_and(G.callpath, c_and(G.path, G.alive, n->loc), n->loc), n->loc);
		G.returned = 1; /* nothing after it matters on this path */
		return;
	default:
		vcg_error(n->loc, "not a statement");
	}
}

/* ---- dead code and mad fusion -------------------------------------------- */

static void mark_comp(const comp *c, int *temp_live)
{
	if (c->base < 0)
		return;
	base *b = &G.b[c->base];
	b->used = 1;
	if (b->parent)
		G.b[b->parent - 1].used = 1;
	if (b->kind == B_TEMP || b->kind == B_DTEX || b->kind == B_SPILL || b->kind == B_PAKEEP)
		temp_live[c->base] = 1;
}

static void mark_cond(int h, int *temp_live)
{
	if (G.cn[h].kind == C_LEAF)
		mark_comp(&G.cn[h].d, temp_live);
	else if (G.cn[h].kind != C_CONST) {
		mark_cond(G.cn[h].a, temp_live);
		mark_cond(G.cn[h].b, temp_live);
	}
}

static void mark_val(const val *v, int *temp_live)
{
	for (int i = 0; i < v->n; i++) {
		if (v->ty == TY_BOOL)
			mark_cond(v->c[i].cn, temp_live);
		else
			mark_comp(&v->c[i], temp_live);
	}
}

static void mark_op(const irop *o, int *temp_live)
{
	for (int k = 0; k < 3; k++)
		mark_val(&o->s[k], temp_live);
	if (o->op == O_MDP || o->op == O_DP4 || o->op == O_IDX)
		G.b[o->mat].used = 1;
	if (o->op == O_SEL)
		for (int l = 0; l < 4; l++)
			if (o->mask >> l & 1)
				mark_cond(o->lc[l], temp_live);
	if (o->op == O_SMP) {
		G.smp[o->smp].used = 1;
		G.smp[o->smp].dep = 1;
	}
}

static void dead_code(void)
{
	int *temp_live = table(0);
	CLEAR(temp_live);
	for (int i = 0; i < G.nb; i++)
		G.b[i].used = 0;
	for (int r = 0; r < G.nroots; r++)
		mark_val(&G.roots[r], temp_live);
	mark_cond(G.killc, temp_live);
	for (int i = G.nops - 1; i >= 0; i--) {
		irop *o = &G.ops[i];
		o->live = temp_live[o->dst] || (G.b[o->dst].once && G.b[o->dst].used);
		if (!o->live)
			continue;
		mark_op(o, temp_live);
	}
	/* a texel is "used" through its coordinate only if the texel is */
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_INPUT)
			G.b[i].used = 0;
	int *dummy = table(1);
	for (int r = 0; r < G.nroots; r++)
		mark_val(&G.roots[r], dummy);
	mark_cond(G.killc, dummy);
	for (int i = 0; i < G.nops; i++)
		if (G.ops[i].live)
			mark_op(&G.ops[i], dummy);
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_TEXEL && G.b[i].used)
			G.smp[G.b[i].sampler].used = 1;
}

/* ---- uniforms that stay in memory -------------------------------------------
 * Instructions reach 128 words of uniforms and constants. When a shader has
 * more, arrays stay in memory, the largest first, and each element it uses
 * is loaded into r registers shortly before it is needed (Sony's compiler
 * loads in the same way, hardware run 66). */
#define SA_WORDS 128

static int uniform_words(const base *b)
{
	int stride = b->str ? b->words : b->n >= 3 ? 4 : b->n;
	return b->rows ? b->rows * stride : b->n;
}

/* words of the uniforms kept in registers, laid out as gxptool does */
static int near_words(void)
{
	int w = 0;
	for (int i = 0; i < G.nb; i++) {
		const base *b = &G.b[i];
		if (b->kind != B_UNIFORM || b->parent || !b->used || b->far)
			continue;
		int a = b->n >= 3 ? 4 : 2;
		w = (w + a - 1) / a * a + uniform_words(b);
	}
	return (w + 3) / 4 * 4;
}

/* and of everything else in the constant block */
static int other_words(void)
{
	int w = G.kmask ? 4 : 0;
	for (int i = 0; i < G.nsmp; i++)
		w += G.smp[i].used && G.smp[i].dep ? 4 : 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_LITERAL && G.b[i].used)
			w += (G.b[i].n + 1) & ~1;
	return w;
}

static void redirect(comp *c, const int *to)
{
	if (c->base >= 0 && to[c->base])
		c->base = to[c->base];
}

/* Arrays indexed while the shader runs, and arrays of structs, are read from
 * memory in any case. */
static void index_in_memory(void)
{
	int any = 0;
	for (int i = 0; i < G.nops; i++)
		any |= G.ops[i].live && G.ops[i].op == O_IDX;
	for (int i = 0; i < G.nb; i++)
		any |= G.b[i].str && G.b[i].used;
	if (any && !G.far_mode) {
		G.far_mode = 1;
		G.others = other_words();
	}
}

/* Choose what stays in memory and point the program at its copies in r
 * registers, which want_uniforms loads. */
static void far_uniforms(vcg_loc loc)
{
	int *whole = table(2), *elems = table(3), *to = table(4);
	CLEAR(whole);
	CLEAR(elems);
	CLEAR(to);
	for (int i = 0; i < G.nops; i++)
		if (G.ops[i].live && (G.ops[i].op == O_MDP || G.ops[i].op == O_DP4))
			whole[G.ops[i].mat] = 1; /* read as a matrix by one instruction */
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_UNIFORM && G.b[i].used)
			elems[G.b[i].parent ? G.b[i].parent - 1 : i] += G.b[i].parent || !G.b[i].rows;
	/* the address takes 2 words, and each load may need one for its offset */
	int need = G.others + 2;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].str && G.b[i].used)
			need += elems[i];
	for (int i = 0; i < G.nops; i++)
		if (G.ops[i].live && G.ops[i].op == O_IDX) {
			need += elems[G.ops[i].mat] * !G.b[G.ops[i].mat].far + 1;
			G.b[G.ops[i].mat].far = 1;
		}
	while (near_words() + need > SA_WORDS) {
		int big = -1;
		for (int i = 0; i < G.nb; i++)
			if (G.b[i].kind == B_UNIFORM && !G.b[i].parent && G.b[i].used && !G.b[i].far && !whole[i] &&
			    uniform_words(&G.b[i]) > elems[i] &&
			    (big < 0 || uniform_words(&G.b[i]) - elems[i] > uniform_words(&G.b[big]) - elems[big]))
				big = i;
		if (big < 0)
			vcg_error(loc, "the shader's uniforms don't fit: whole matrices and constants need more than %d words",
			          SA_WORDS);
		G.b[big].far = 1;
		need += elems[big];
	}
	int nb = G.nb;
	G.mem0 = nb;
	for (int i = 0; i < nb; i++) {
		int top = G.b[i].parent ? G.b[i].parent - 1 : i;
		if (G.b[i].kind != B_UNIFORM || !G.b[i].used || !G.b[top].far || (top == i && G.b[i].rows))
			continue;
		to[i] = new_base(B_DTEX, G.b[i].n, "_mem", loc);
		G.b[to[i]].mem = i + 1;
		G.b[to[i]].used = 1;
	}
	G.mem1 = G.nb;
	for (int i = 0; i < G.nops; i++)
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < 4; j++)
				if (j < G.ops[i].s[k].n && G.ops[i].s[k].ty != TY_BOOL)
					redirect(&G.ops[i].s[k].c[j], to);
	for (int i = 0; i < G.ncn; i++)
		if (G.cn[i].kind == C_LEAF)
			redirect(&G.cn[i].d, to);
	for (int r = 0; r < G.nroots; r++)
		for (int j = 0; j < G.roots[r].n; j++)
			redirect(&G.roots[r].c[j], to);
	for (int k = 0; k < G.nvo; k++)
		for (int j = 0; j < G.vo[k].v.n; j++)
			redirect(&G.vo[k].v.c[j], to);
}

static int cond_uses(int h, int t)
{
	if (G.cn[h].kind == C_LEAF)
		return G.cn[h].d.base == t;
	if (G.cn[h].kind == C_CONST)
		return 0;
	return cond_uses(G.cn[h].a, t) + cond_uses(G.cn[h].b, t);
}

static int uses_of(int t)
{
	int n = cond_uses(G.killc, t);
	for (int i = 0; i < G.nops; i++)
		if (G.ops[i].live) {
			for (int k = 0; k < 3; k++)
				for (int j = 0; j < G.ops[i].s[k].n; j++)
					n += G.ops[i].s[k].ty == TY_BOOL ? cond_uses(G.ops[i].s[k].c[j].cn, t)
					                                 : G.ops[i].s[k].c[j].base == t;
			if (G.ops[i].op == O_SEL)
				for (int l = 0; l < 4; l++)
					if (G.ops[i].mask >> l & 1)
						n += cond_uses(G.ops[i].lc[l], t);
		}
	for (int r = 0; r < G.nroots; r++)
		for (int j = 0; j < G.roots[r].n; j++)
			n += G.roots[r].c[j].base == t;
	return n;
}

/* lanes of v (over mask m) refer to one base and no constants */
static int one_base(const val *v, unsigned m)
{
	int b = -1;
	for (int i = 0; i < 4; i++) {
		if (!(m >> i & 1))
			continue;
		if (v->c[i].base < 0 || (b >= 0 && v->c[i].base != b))
			return -1;
		b = v->c[i].base;
	}
	return b;
}

static int table_swz(const val *v, unsigned m, int entries)
{
	for (int e = 0; e < entries; e++) {
		int ok = 1;
		for (int i = 0; i < 4 && ok; i++)
			if (m >> i & 1)
				ok = kSwz4[e][i] == "xyzw"[v->c[i].ch];
		if (ok)
			return e;
	}
	return -1;
}

static int is_temp_val(const val *v, unsigned m)
{
	int b = one_base(v, m);
	return b >= 0 && G.b[b].kind == B_TEMP;
}

/* Maths on uniforms and constants alone gives the same for every pixel. Pixel
 * shaders do it in the secondary program, which the GPU runs once per draw
 * and which leaves its results next to the uniforms (Sony's compiler does the
 * same). Only while there is plenty of room there. */
static int g_no_jumps; /* they make more values live at once */
static int g_no_pixel_jumps, g_pixel_jumps; /* without those per pixel; how many there are */
static int g_no_once; /* it didn't fit */
static void once_per_draw(void)
{
	int *once = table(29), words = near_words() + other_words(), any = 0;
	CLEAR(once);
	if (g_no_once || G.far_mode || G.tight || G.maxb != SOMEB)
		return;
	/* uniforms that are going to stay in memory (index_in_memory) */
	for (int i = 0; i < G.nops; i++)
		if (G.ops[i].live && G.ops[i].op == O_IDX)
			return;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].str && G.b[i].used)
			return;
	for (int i = 0; i < G.nops; i++) {
		const irop *o = &G.ops[i];
		int ok = o->live && (o->op == O_MUL || o->op == O_ADD || o->op == O_MIN || o->op == O_MAX || o->op == O_RCP ||
		                     o->op == O_RSQ || o->op == O_EXP || o->op == O_LOG || o->op == O_LOGA || o->op == O_FRC ||
		                     o->op == O_DP);
		for (int k = 0; k < 2 && ok; k++)
			for (int j = 0; j < o->s[k].n; j++) {
				int b = o->s[k].c[j].base;
				ok &= o->s[k].ty != TY_BOOL && (b < 0 || G.b[b].kind == B_UNIFORM || G.b[b].kind == B_LITERAL || once[b]);
			}
		if (ok) {
			once[o->dst] = 1;
			words += (G.b[o->dst].n + 1) & ~1;
			any = 1;
		}
	}
	/* the constants the code needs are not counted yet */
	if (!any || words > 100)
		return;
	for (int b = 0, n = 0; b < G.nb; b++)
		if (once[b]) {
			G.b[b].kind = B_LITERAL;
			G.b[b].once = 1;
			snprintf(G.b[b].name, sizeof(G.b[b].name), "_u%d", n++);
		}
}

/* Pixel shaders: every mul used by one add becomes a mad with it, and the
 * sign or absolute value of a source goes into the instruction reading it. */
/* Pixel shaders: leave out the lanes that nothing reads, such as an alpha that
 * a constant replaces in the end. */
static void trim_lanes(void)
{
	int *need = table(31);
	CLEAR(need);
	for (int r = 0; r < G.nroots; r++)
		for (int j = 0; j < G.roots[r].n; j++)
			if (G.roots[r].c[j].base >= 0)
				need[G.roots[r].c[j].base] |= 1 << G.roots[r].c[j].ch;
	for (int i = 0; i < G.ncn; i++)
		if (G.cn[i].kind == C_LEAF && G.cn[i].d.base >= 0)
			need[G.cn[i].d.base] |= 1 << G.cn[i].d.ch;
	for (int i = G.nops - 1; i >= 0; i--) {
		irop *o = &G.ops[i];
		if (!o->live)
			continue;
		int lanes = o->op == O_MUL || o->op == O_ADD || o->op == O_MIN || o->op == O_MAX || o->op == O_MAD ||
		            o->op == O_FRC || o->op == O_SEL;
		if (lanes && G.b[o->dst].kind == B_TEMP && (o->mask & (unsigned)need[o->dst])) {
			int n = 4;
			o->mask &= (unsigned)need[o->dst];
			while (!(o->mask >> (n - 1) & 1))
				n--;
			if (n < G.b[o->dst].n)
				G.b[o->dst].n = n;
			for (int k = 0; k < 3; k++) {
				if (o->s[k].n > n)
					o->s[k].n = n;
				for (int j = 0; j < o->s[k].n; j++)
					if (!(o->mask >> j & 1))
						o->s[k].c[j] = (comp){ -1, 0, 0, 0 };
			}
		}
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < o->s[k].n && j < 4 && o->s[k].ty != TY_BOOL; j++)
				if (o->s[k].c[j].base >= 0)
					need[o->s[k].c[j].base] |= 1 << o->s[k].c[j].ch;
	}
}

static void fold_ops(void)
{
	int *uses = table(26), *by = table(27);
	CLEAR(uses);
	CLEAR(by);
	for (int i = 0; i < G.nops; i++) {
		const irop *o = &G.ops[i];
		if (!o->live)
			continue;
		by[o->dst] = i + 1;
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < o->s[k].n && o->s[k].ty != TY_BOOL; j++)
				if (o->s[k].c[j].base >= 0)
					uses[o->s[k].c[j].base]++;
	}
	/* conditions and results read it too: not for one op alone */
	for (int i = 0; i < G.ncn; i++)
		if (G.cn[i].kind == C_LEAF && G.cn[i].d.base >= 0)
			uses[G.cn[i].d.base] += 100;
	for (int r = 0; r < G.nroots; r++)
		for (int j = 0; j < G.roots[r].n; j++)
			if (G.roots[r].c[j].base >= 0)
				uses[G.roots[r].c[j].base] += 100;
	for (int i = 0; i < G.nops; i++) {
		irop *a = &G.ops[i];
		if (!a->live)
			continue;
		for (int side = 0; side < 2 && a->op == O_ADD; side++) {
			const val mv = a->s[side];
			int t = one_base(&mv, a->mask);
			if (t < 0 || G.b[t].kind != B_TEMP || uses[t] != mv.n || !by[t] || G.ops[by[t] - 1].op != O_MUL)
				continue;
			irop *m = &G.ops[by[t] - 1];
			val x = m->s[0], y = m->s[1], c = a->s[1 - side];
			x.n = y.n = mv.n;
			for (int l = 0; l < mv.n; l++) {
				x.c[l] = m->s[0].c[mv.c[l].ch];
				y.c[l] = m->s[1].c[mv.c[l].ch];
			}
			a->op = O_MAD;
			a->neg2 = side == 1 && a->neg;
			a->neg = m->neg ^ (side == 0 && a->neg);
			a->s[0] = x;
			a->s[1] = y;
			a->s[2] = c;
			m->live = 0;
		}
		/* (x + k) * c with constants k and c is x * c + k * c, one mad, as
		 * Sony writes it */
		for (int side = 0; side < 2 && a->op == O_MUL; side++) {
			const val av = a->s[side], c = a->s[1 - side];
			int t = one_base(&av, a->mask), k = 0;
			if (t < 0 || G.b[t].kind != B_TEMP || uses[t] != av.n || !by[t] || G.ops[by[t] - 1].op != O_ADD || !all_const(&c))
				continue;
			const irop *m = &G.ops[by[t] - 1];
			while (k < 2 && !all_const(&m->s[k]))
				k++;
			if (k == 2)
				continue;
			val x = m->s[1 - k], w = c;
			x.n = av.n;
			for (int l = 0; l < av.n; l++) {
				x.c[l] = m->s[1 - k].c[av.c[l].ch];
				w.c[l].k = m->s[k].c[av.c[l].ch].k * c.c[l].k;
			}
			a->op = O_MAD;
			/* the add may negate its first source; the mul its first */
			a->neg2 = (m->neg && k == 0) ^ a->neg;
			a->neg ^= m->neg && k == 1;
			a->s[0] = x;
			a->s[1] = c;
			a->s[2] = w;
			G.ops[by[t] - 1].live = 0;
		}
	}
	for (int i = 0; i < G.nops; i++) {
		irop *a = &G.ops[i];
		if (!a->live || (a->op != O_MUL && a->op != O_ADD && a->op != O_MIN && a->op != O_MAX && a->op != O_MAD))
			continue;
		for (int k = 0; k < (a->op == O_MAD ? 3 : 2); k++) {
			int t = one_base(&a->s[k], a->mask);
			if (t < 0 || G.b[t].kind != B_TEMP || !by[t])
				continue;
			const irop *m = &G.ops[by[t] - 1];
			if (m->op != O_MAX || !m->neg || !same_val(&m->s[0], &m->s[1]))
				continue;
			if (a->op != O_MAD && k == 1) {
				/* only the first source has it */
				if (a->neg || a->abs[0])
					continue;
				val s = a->s[0];
				a->s[0] = a->s[1];
				a->s[1] = s;
			}
			int at = a->op == O_MAD ? k : 0;
			val v = m->s[0], w = a->s[at];
			v.n = w.n;
			for (int l = 0; l < w.n; l++)
				v.c[l] = m->s[0].c[w.c[l].ch];
			a->s[at] = v;
			a->abs[at] = 1;
		}
	}
}

/* floor(x) is x - frac(x), two instructions. The GPU's frc takes two values
 * and gives a - floor(b): one for b - floor(x), and one for -floor(x), which
 * the instructions that use it can take with the other sign. */
static void fold_floors(void)
{
	int *uses = table(26), *by = table(27);
	CLEAR(uses);
	CLEAR(by);
	for (int i = 0; i < G.nops; i++) {
		const irop *o = &G.ops[i];
		if (!o->live)
			continue;
		by[o->dst] = i + 1;
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < o->s[k].n && o->s[k].ty != TY_BOOL; j++)
				if (o->s[k].c[j].base >= 0)
					uses[o->s[k].c[j].base]++;
	}
	for (int i = 0; i < G.ncn; i++)
		if (G.cn[i].kind == C_LEAF && G.cn[i].d.base >= 0)
			uses[G.cn[i].d.base] += 1000;
	for (int r = 0; r < G.nroots; r++)
		for (int j = 0; j < G.roots[r].n; j++)
			if (G.roots[r].c[j].base >= 0)
				uses[G.roots[r].c[j].base] += 1000;
	for (int i = 0; i < G.nops; i++) {
		irop *a = &G.ops[i];
		if (!a->live || a->op != O_ADD || !a->neg || a->abs[0] || G.b[a->dst].kind != B_TEMP)
			continue;
		int t = one_base(&a->s[0], a->mask);
		if (t < 0 || G.b[t].kind != B_TEMP || !by[t] || uses[t] != a->s[0].n)
			continue;
		irop *f = &G.ops[by[t] - 1];
		if (f->op != O_FRC || f->s[1].n || !f->live)
			continue;
		/* the same x in both, lane by lane */
		int ok = 1;
		for (int l = 0; l < 4; l++)
			if (a->mask >> l & 1)
				ok &= same_comp(&f->s[0].c[a->s[0].c[l].ch], &a->s[1].c[l]);
		/* everything that reads the floor can take it negated */
		int d = a->dst, left = uses[d];
		for (int k = i + 1; k < G.nops && ok && left > 0; k++) {
			const irop *u = &G.ops[k];
			if (!u->live)
				continue;
			int in = 0, n = 0;
			for (int q = 0; q < 3; q++)
				for (int j = 0; j < u->s[q].n && u->s[q].ty != TY_BOOL; j++)
					if (u->s[q].c[j].base == d) {
						in |= 1 << q;
						n++;
					}
			if (!in)
				continue;
			left -= n;
			for (int q = 0; q < 3; q++)
				if (in >> q & 1)
					ok &= one_base(&u->s[q], u->mask) == d && !u->abs[q] && n == u->s[q].n;
			/* not -b - floor(x); of one source only */
			ok &= (in & (in - 1)) == 0 && (u->op == O_MUL || u->op == O_MAD || (u->op == O_ADD && !(u->neg && in == 2)));
			if (u->op == O_MUL && in == 2)
				ok &= !u->abs[0];
			if (u->op == O_ADD && !u->neg)
				ok &= !u->abs[0] && !u->abs[1];
		}
		if (!ok || left)
			continue;
		val x = f->s[0], lanes = a->s[0];
		for (int k = i + 1; k < G.nops; k++) {
			irop *u = &G.ops[k];
			int q = -1;
			for (int j = 0; j < 3 && u->live; j++)
				if (u->s[j].n && u->s[j].ty != TY_BOOL && one_base(&u->s[j], u->mask) == d)
					q = j;
			if (q < 0)
				continue;
			if (u->op == O_MUL) {
				/* only the first source has a sign */
				if (q == 1) {
					val s = u->s[0];
					u->s[0] = u->s[1];
					u->s[1] = s;
				}
				u->neg ^= 1;
			} else if (u->op == O_MAD) {
				if (q == 2)
					u->neg2 ^= 1;
				else
					u->neg ^= 1;
			} else if (u->neg) { /* b - floor(x): all in the frc */
				val s = x;
				s.n = u->s[1].n;
				for (int l = 0; l < s.n; l++)
					s.c[l] = u->mask >> l & 1 ? x.c[lanes.c[u->s[0].c[l].ch].ch] : (comp){ -1, 0, 0, 0 };
				u->op = O_FRC;
				u->neg = 0;
				u->s[0] = u->s[1];
				u->s[1] = s;
			} else { /* b + floor(x) = b - (-floor(x)) */
				if (q == 1) {
					val s = u->s[0];
					u->s[0] = u->s[1];
					u->s[1] = s;
				}
				u->neg = 1;
			}
		}
		/* the floor itself, negated; nothing may read it any more */
		a->op = O_FRC;
		a->neg = 0;
		a->s[0] = vconst(0, a->s[1].n);
		f->live = 0;
	}
}

static int defs_of(int b, int *at);
static void insert_op(int at, int op, int dst, unsigned mask, const val *v, int jump, vcg_loc loc);

/* (c.xyz, c.w * a): c * (1, 1, 1, a), one instruction that can write the
 * color itself (Sony: mul.f16 pa0.xyzw, i0.111x, i1.xyzw) */
static void fold_alpha(void)
{
	val *v = &G.roots[0];
	int j = -1, c = -1, by = -1, uses = 0;
	for (int l = 0; l < 4; l++)
		if (v->c[l].base < 0)
			return;
		else if (v->c[l].base == v->c[(l + 1) & 3].base || v->c[l].base == v->c[(l + 2) & 3].base)
			c = v->c[l].base;
	for (int l = 0; l < 4; l++)
		if (v->c[l].base != c)
			j = j < 0 ? l : 4;
		else if (v->c[l].ch != l)
			return;
	if (c < 0 || j < 0 || j > 3 || G.has_kill)
		return;
	int t = v->c[j].base;
	if (G.b[t].kind != B_TEMP || G.b[t].n != 1 || uses_of(t) != 1)
		return;
	for (int i = 0; i < G.nops; i++)
		if (G.ops[i].live && G.ops[i].dst == t) {
			by = i;
			uses++;
		}
	if (uses != 1 || G.ops[by].op != O_MUL || G.ops[by].neg || G.ops[by].abs[0] || G.ops[by].abs[1])
		return;
	for (int i = by; i < G.nops; i++)
		if (G.ops[i].live && G.ops[i].dst == c)
			return;
	irop *o = &G.ops[by];
	int q = o->s[0].c[0].base == c && o->s[0].c[0].ch == j ? 0 : o->s[1].c[0].base == c && o->s[1].c[0].ch == j ? 1 : -1;
	/* (c.w * a) * b: c.w * (a * b) */
	for (int k = 0; k < 2 && q < 0; k++) {
		int b = o->s[k].c[0].base, at = 0;
		if (b < 0 || G.b[b].kind != B_TEMP || G.b[b].n != 1 || uses_of(b) != 1 || defs_of(b, &at) != 1)
			continue;
		irop *w = &G.ops[at];
		if (w->op != O_MUL || w->neg || w->abs[0] || w->abs[1])
			continue;
		for (int e = 0; e < 2 && q < 0; e++)
			if (w->s[e].c[0].base == c && w->s[e].c[0].ch == j) {
				int def = 0, r = o->s[1 - k].c[0].base;
				if (r >= 0 && defs_of(r, &def) && def > at)
					break; /* not known yet at the first product */
				comp t = w->s[e].c[0];
				w->s[e].c[0] = o->s[1 - k].c[0];
				o->s[1 - k].c[0] = t;
				q = 1 - k;
			}
	}
	if (q < 0)
		return;
	comp a = o->s[1 - q].c[0];
	int d = new_base(B_TEMP, 4, NULL, o->loc);
	G.b[d].used = 1;
	o->dst = d;
	o->mask = 0xf;
	o->s[0] = vconst(1, 4);
	o->s[0].c[j] = a;
	o->s[1] = *v;
	o->s[1].c[j] = (comp){ c, j, 0, 0 };
	*v = vbase(d);
}

/* the one base v's lanes over m read besides constants; -1 none, -2 several */
static int only_base(const val *v, unsigned m)
{
	int b = -1;
	for (int l = 0; l < v->n; l++)
		if ((m >> l & 1) && v->c[l].base >= 0) {
			if (b >= 0 && v->c[l].base != b)
				return -2;
			b = v->c[l].base;
		}
	return b;
}

/* ops that define b, and in *at the last one */
static int defs_of(int b, int *at)
{
	int n = 0;
	for (int i = 0; i < G.nops; i++)
		if (G.ops[i].live && G.ops[i].dst == b) {
			n++;
			*at = i;
		}
	return n;
}

/* p + (-a.x, a.y): p + a.xy * (-1, 1), and p + (-a.x, 0): p - (a.x, 0). The
 * places around a pixel an outline looks at (Sony: mad2.f32 pa6.xy, r22.xyzw,
 * sa18.xyzw, pa0.xyzw). */
static void fold_signs(void)
{
	for (int i = 0; i < G.nops; i++)
		for (int q = 0; q < 2; q++) {
			irop *a = &G.ops[i];
			if (!a->live || a->op != O_ADD || a->neg || a->abs[0] || a->s[q].n < 2)
				continue;
			val v = a->s[q], sign = vconst(1, a->s[q].n);
			int minus = 0, plus = 0, zero = 0, times = 0, n = v.n;
			for (int j = 0; j < n; j++) {
				int b = v.c[j].base, at = 0;
				if (b < 0) {
					zero += v.c[j].k == 0.0f;
					plus += v.c[j].k != 0.0f;
					continue;
				}
				const irop *d = G.b[b].kind == B_TEMP && defs_of(b, &at) == 1 ? &G.ops[at] : NULL;
				int ch = v.c[j].ch, f = d && d->op == O_MUL && !d->abs[0] && !d->abs[1] && G.b[b].n == 1 ? 0 : -1;
				f = f < 0 ? -1 : d->s[0].c[ch].base < 0 ? 0 : d->s[1].c[ch].base < 0 ? 1 : -1;
				if (f >= 0 && d->s[1 - f].c[ch].base >= 0 && defs_of(d->s[1 - f].c[ch].base, &at) <= 1) {
					/* a.x * k worked out on its own: k instead of 1 */
					v.c[j] = d->s[1 - f].c[ch];
					sign.c[j].k = d->neg ? -d->s[f].c[ch].k : d->s[f].c[ch].k;
					times++;
					continue;
				}
				if (d && d->op == O_ADD && d->neg && !d->abs[0] && d->s[1].c[v.c[j].ch].base < 0 && d->s[1].c[v.c[j].ch].k == 0.0f &&
				    d->s[0].c[v.c[j].ch].base >= 0 && defs_of(d->s[0].c[v.c[j].ch].base, &at) <= 1) {
					v.c[j] = d->s[0].c[v.c[j].ch];
					sign.c[j].k = -1;
					minus++;
				} else
					plus++;
			}
			if (times ? zero || only_base(&a->s[q], (1u << n) - 1) >= 0 || only_base(&v, (1u << n) - 1) < 0 :
			            !minus || (plus && (zero || only_base(&v, (1u << n) - 1) < 0)))
				continue;
			val other = a->s[1 - q];
			a->s[0] = v;
			a->s[1] = other;
			if (!plus && !times) {
				a->neg = 1;
				continue;
			}
			a->op = O_MAD;
			a->s[1] = sign;
			a->s[2] = other;
		}
}

/* a + (b - a) * t with a in an input, a texel or a uniform: a is needed in an
 * internal register for the sum, so it goes there first, and b - a reads it
 * from there (Sony: pack, mad3 g1neg, mad). */
static void share_base(void)
{
	for (int i = 0; i < G.nops && G.nops + 2 < G.maxops; i++) {
		const irop *d = &G.ops[i];
		if (!d->live || d->op != O_ADD || !d->neg || d->abs[0] || d->jump || d->dst < 0 || G.b[d->dst].kind != B_TEMP)
			continue;
		unsigned m = d->mask;
		int a = one_base(&d->s[0], m), n = d->s[0].n, at = 0, use = -1;
		if (n < 3 || a < 0 || G.b[a].kind == B_TEMP || uses_of(d->dst) != n || defs_of(d->dst, &at) != 1)
			continue;
		for (int k = i + 1; k < G.nops && k < i + 6; k++) {
			const irop *u = &G.ops[k];
			if (!u->live)
				continue;
			if (u->op == O_SMP || u->jump)
				break;
			if (u->op == O_MAD && !u->neg2 && !u->abs[2] && u->mask == m && (one_base(&u->s[0], m) == d->dst || one_base(&u->s[1], m) == d->dst)) {
				int same = 1;
				for (int l = 0; l < 4; l++)
					same &= !(m >> l & 1) || same_comp(&u->s[2].c[l], &d->s[0].c[l]);
				use = same ? k : -1;
				break;
			}
		}
		if (use < 0)
			continue;
		val v = d->s[0];
		vcg_loc loc = d->loc;
		int t = new_base(B_TEMP, n, NULL, loc);
		G.b[t].used = 1;
		insert_op(i, O_MOV, t, m, &v, 0, loc);
		for (int l = 0; l < 4; l++)
			if (m >> l & 1)
				G.ops[i + 1].s[0].c[l] = G.ops[use + 1].s[2].c[l] = (comp){ t, l, 0, 0 };
		i++;
	}
}

/* v.x * k + v.y * l + v.z * m written out, with uniforms or constants from one
 * place: a dot product. It needs v in an internal register, and with that is
 * one instruction less (Sony: a pack and a dp3 for a color's brightness). */
static void fold_dots(void)
{
	int *uses = table(26), *by = table(27), *defs = table(34);
	CLEAR(uses);
	CLEAR(by);
	CLEAR(defs);
	for (int i = 0; i < G.nops; i++) {
		const irop *o = &G.ops[i];
		if (!o->live)
			continue;
		if (o->dst >= 0) {
			by[o->dst] = i + 1;
			defs[o->dst]++;
		}
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < o->s[k].n && o->s[k].ty != TY_BOOL; j++)
				if (o->s[k].c[j].base >= 0)
					uses[o->s[k].c[j].base]++;
	}
	for (int i = 0; i < G.ncn; i++)
		if (G.cn[i].kind == C_LEAF && G.cn[i].d.base >= 0)
			uses[G.cn[i].d.base] += 100;
	for (int i = G.nops - 1; i >= 0; i--) {
		comp v[4], k[4];
		int n = 0, at = i, chain[4], done = 0;
		while (n < 4) {
			const irop *o = &G.ops[at];
			if (!o->live || (o->op != O_MAD && o->op != O_MUL) || o->mask != 1 || o->neg2 || o->abs[0] || o->abs[1] || o->abs[2] ||
			    G.b[o->dst].kind != B_TEMP || defs[o->dst] != 1)
				break;
			/* the factor that differs from pixel to pixel first */
			comp x = o->s[0].c[0], y = o->s[1].c[0];
			if (x.base < 0 || G.b[x.base].kind == B_UNIFORM || G.b[x.base].kind == B_LITERAL) {
				comp t = x;
				x = y;
				y = t;
			}
			if (x.base < 0 || (G.b[x.base].kind != B_TEMP && G.b[x.base].kind != B_INPUT && G.b[x.base].kind != B_TEXEL && G.b[x.base].kind != B_DTEX) ||
			    defs[x.base] > 1 || (y.base >= 0 && G.b[y.base].kind != B_UNIFORM && G.b[y.base].kind != B_LITERAL) ||
			    (o->neg && y.base >= 0))
				break;
			if (o->neg)
				y.k = -y.k;
			int ok = n == 0 || (x.base == v[0].base && y.base == k[0].base);
			for (int j = 0; j < n; j++)
				ok &= v[j].ch != x.ch;
			if (!ok)
				break;
			chain[n] = at;
			v[n] = x;
			k[n++] = y;
			if (o->op == O_MUL) {
				done = 1;
				break;
			}
			int c = o->s[2].c[0].base;
			if (c < 0 || G.b[c].kind != B_TEMP || G.b[c].n != 1 || uses[c] != 1 || !by[c])
				break;
			at = by[c] - 1;
		}
		if (!done || n < 3)
			continue;
		irop *o = &G.ops[i];
		o->op = O_DP;
		o->neg = 0;
		o->s[0].n = o->s[1].n = n;
		o->s[2].n = 0;
		for (int j = 0, l = 0; j < 4; j++) /* in the order of v's lanes */
			for (int q = 0; q < n; q++)
				if (v[q].ch == j) {
					o->s[0].c[l] = v[q];
					o->s[1].c[l++] = k[q];
				}
		for (int q = 1; q < n; q++)
			G.ops[chain[q]].live = 0;
	}
}

static void insert_op(int at, int op, int dst, unsigned mask, const val *v, int jump, vcg_loc loc)
{
	memmove(&G.ops[at + 1], &G.ops[at], sizeof(irop) * (size_t)(G.nops++ - at));
	irop *o = &G.ops[at];
	memset(o, 0, sizeof(*o));
	o->op = op;
	o->dst = dst;
	o->mask = mask;
	o->s[0] = *v;
	o->live = 1;
	o->jump = jump;
	o->vout = -1;
	o->loc = loc;
}

/* can what op writes go to other lanes, or fewer? */
static int any_lane(int op, int one)
{
	return op == O_MUL || op == O_ADD || op == O_MIN || op == O_MAX || op == O_MAD || op == O_FRC ||
	       (one && (op == O_DP || op == O_DSX || op == O_DSY || op == O_RCP || op == O_RSQ || op == O_EXP || op == O_LOG || op == O_LOGA));
}

/* which operand of a product is a constant, -1: none */
static int factor(const irop *o)
{
	if (o->op != O_MUL && o->op != O_MAD)
		return -1;
	return o->s[0].c[0].base < 0 ? 0 : o->s[1].c[0].base < 0 ? 1 : -1;
}

/* A vector whose lanes come from the same op on different values, as (a * k +
 * l, b * k + l): the op works on all of them at once. One operand may have to
 * be put together, from values that gather() then works out in place. */
static void pair_up(void)
{
	for (int i = G.nops - 1; i >= 0; i--)
		for (int k = 0; k < 3; k++) {
			val *v = &G.ops[i].s[k];
			if (!G.ops[i].live || v->ty == TY_BOOL || v->n < 2 || G.ops[i].op == O_IDX || G.ops[i].op == O_MDP)
				continue;
			int at[4], n = v->n, ok = 1, last = 0;
			for (int j = 0; j < n && ok; j++) {
				int b = v->c[j].base;
				ok = b >= 0 && G.b[b].kind == B_TEMP && G.b[b].n == 1 && uses_of(b) == 1 && defs_of(b, &at[j]) == 1;
				if (!ok)
					break;
				const irop *o = &G.ops[at[j]], *f = &G.ops[at[0]];
				ok = (o->op == O_MUL || o->op == O_ADD || o->op == O_MAD) && o->op == f->op && o->neg2 == f->neg2 &&
				     (o->neg == f->neg || (factor(o) >= 0 && factor(o) == factor(f))) &&
				     o->abs[0] == f->abs[0] && o->abs[1] == f->abs[1] && o->abs[2] == f->abs[2] && at[j] < i;
				last = at[j] > last ? at[j] : last;
			}
			/* some of them negated: that goes into the constant they multiply by */
			int apart = 0, mixed = 0;
			for (int j = 1; j < n && ok; j++)
				mixed |= G.ops[at[j]].neg != G.ops[at[0]].neg;
			for (int j = 0; j < n && ok && mixed; j++)
				ok = factor(&G.ops[at[j]]) >= 0;
			for (int j = 0; j < n && ok && mixed; j++) {
				irop *o = &G.ops[at[j]];
				if (o->neg) {
					comp *c = &o->s[factor(o)].c[0];
					c->k = -c->k;
					o->neg = 0;
				}
			}
			for (int q = 0; q < 3 && ok; q++) {
				if (!G.ops[at[0]].s[q].n)
					continue;
				int same = 1, near = 1, temps = 1, consts = 1;
				for (int j = 0; j < n; j++) {
					const comp *c = &G.ops[at[j]].s[q].c[0], *d = &G.ops[at[0]].s[q].c[0];
					int def = 0;
					consts &= c->base < 0;
					same &= same_comp(c, d);
					near &= c->base >= 0 && c->base == d->base && c->ch == d->ch + j && d->ch % 2 == 0;
					temps &= c->base >= 0 && G.b[c->base].kind == B_TEMP && G.b[c->base].n == 1 && defs_of(c->base, &def) == 1 &&
					         any_lane(G.ops[def].op, 1) && !G.ops[def].jump;
				}
				if (near && n > 2 && G.b[G.ops[at[0]].s[q].c[0].base].kind != B_TEMP)
					near = 0; /* only pairs can be read from those */
				ok = same || near || temps || consts;
				apart += !same && !near && !consts;
			}
			if (!ok || apart > 1)
				continue;
			irop w = G.ops[at[0]];
			w.dst = new_base(B_TEMP, n, NULL, w.loc);
			G.b[w.dst].used = 1;
			w.mask = (1u << n) - 1;
			for (int q = 0; q < 3; q++)
				if (w.s[q].n) {
					w.s[q].n = n;
					for (int j = 0; j < n; j++)
						w.s[q].c[j] = G.ops[at[j]].s[q].c[0];
				}
			for (int j = 0; j < n; j++) {
				G.ops[at[j]].live = 0;
				v->c[j] = (comp){ w.dst, j, 0, 0 };
			}
			G.ops[last] = w;
		}
}

#define GATHER_SPAN 4 /* operations a vector may wait for its last lane */
/* Pixel shaders: a vector put together from several values. Those used only
 * there are worked out in their lanes of it, and only the others have to be
 * moved in (Sony: mov.f32 i1.w, pa6.yyyy; min.f32 i1.x, ...; then i1.xxxw). */
static void gather(void)
{
	int *uses = table(26), *by = table(27), *defs = table(34);
	CLEAR(uses);
	CLEAR(by);
	CLEAR(defs);
	for (int i = 0; i < G.nops; i++) {
		const irop *o = &G.ops[i];
		if (!o->live)
			continue;
		if (o->dst >= 0) {
			by[o->dst] = i + 1;
			defs[o->dst]++;
		}
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < o->s[k].n && o->s[k].ty != TY_BOOL; j++)
				if (o->s[k].c[j].base >= 0)
					uses[o->s[k].c[j].base]++;
	}
	for (int i = 0; i < G.ncn; i++)
		if (G.cn[i].kind == C_LEAF && G.cn[i].d.base >= 0)
			uses[G.cn[i].d.base] += 100;
	for (int r = 0; r < G.nroots; r++)
		for (int j = 0; j < G.roots[r].n; j++)
			if (G.roots[r].c[j].base >= 0)
				uses[G.roots[r].c[j].base]++;
	for (int i = 0; i <= G.nops; i++)
		for (int k = 0; k < (i < G.nops ? 3 : G.nroots); k++) {
			val *v = i < G.nops ? &G.ops[i].s[k] : &G.roots[k];
			if ((i < G.nops && !G.ops[i].live) || v->ty == TY_BOOL || v->n < 2 || one_base(v, (1u << v->n) - 1) >= 0)
				continue;
			/* the lanes that are read; nothing is moved into the others */
			unsigned rd = (1u << v->n) - 1;
			if (i < G.nops && any_lane(G.ops[i].op, 0))
				rd &= G.ops[i].mask;
			if (!rd || one_base(v, rd) >= 0)
				continue;
			/* read twice, as in dot(v, v) */
			int twin = i < G.nops && k == 0 && G.ops[i].s[1].n == v->n && G.ops[i].s[1].ty != TY_BOOL && same_val(v, &G.ops[i].s[1]);
			int home[4], values = 0, others = 0, hard = 0, first = G.nops, last = 0; /* the lane that holds it, -1: moved in */
			for (int j = 0; j < v->n; j++) {
				int b = v->c[j].base, here = 0, straight = 1;
				home[j] = -1;
				if (!(rd >> j & 1) && b < 0)
					continue;
				for (int l = 0; l < v->n; l++)
					if (v->c[l].base == b) {
						here++;
						straight &= v->c[l].ch == l;
					}
				here *= 1 + twin;
				int one = b >= 0 && G.b[b].n == 1;
				/* read elsewhere too, but only before */
				int more = one && uses[b] > here && uses[b] < here + 3 && i < G.nops;
				for (int l = i; more && l < G.nops; l++)
					for (int q = 0; q < 3; q++)
						for (int e = 0; e < G.ops[l].s[q].n && G.ops[l].live && G.ops[l].s[q].ty != TY_BOOL; e++)
							more &= G.ops[l].s[q].c[e].base != b || (l == i && (q == k || (twin && q == 1)));
				if (b < 0 || G.b[b].kind != B_TEMP || (uses[b] != here && !more) || defs[b] != 1 || (!one && !straight) ||
				    !any_lane(G.ops[by[b] - 1].op, one) || G.ops[by[b] - 1].jump) {
					others++;
					hard += b >= 0 || !special_char(v->c[j].k); /* 0, 1, 2 and 0.5 fit in a swizzle */
					continue;
				}
				home[j] = j;
				for (int l = 0; l < j && one; l++)
					if (v->c[l].base == b && home[j] == j)
						home[j] = home[l];
				for (int l = 0; l < j; l++)
					here -= v->c[l].base == b;
				int seen = 0;
				for (int l = 0; l < j; l++)
					seen |= v->c[l].base == b;
				values += !seen;
				first = by[b] - 1 < first ? by[b] - 1 : first;
				last = by[b] - 1 > last ? by[b] - 1 : last;
			}
			/* a copy, a choice or a coordinate gets them moved there at once */
			int op = i < G.nops ? G.ops[i].op : -1, moves = op == O_MOV || op == O_SEL;
			if (!values || (values < 2 && (moves || !hard)) || G.nops + 5 > G.maxops)
				continue;
			/* not across a texture read, where it would be kept for long */
			int across = 0;
			for (int j = first; j < (others ? i : last); j++)
				across |= G.ops[j].live && G.ops[j].op == O_SMP;
			/* nor from far before: all four lanes would wait with it */
			int span = 0;
			for (int j = first; j < i; j++)
				span += G.ops[j].live;
			if (across || (span > GATHER_SPAN && (others || values < v->n)))
				continue;
			vcg_loc loc = i < G.nops ? G.ops[i].loc : G.ops[last].loc;
			int t = new_base(B_TEMP, v->n, NULL, loc);
			G.b[t].used = 1;
			const val was = *v;
			for (int j = 0; j < v->n; j++)
				v->c[j] = (comp){ t, home[j] < 0 ? j : home[j], 0, 0 };
			if (twin)
				G.ops[i].s[1] = *v;
			for (int j = 0; j < was.n; j++) {
				int b = was.c[j].base, one = b >= 0 && G.b[b].n == 1;
				if (home[j] != j)
					continue;
				irop *o = &G.ops[by[b] - 1];
				if (o->dst != t)
					o->mask = 0;
				for (int l = 0; l < i && one; l++)
					for (int q = 0; q < 3; q++)
						for (int e = 0; e < G.ops[l].s[q].n && G.ops[l].s[q].ty != TY_BOOL; e++)
							if (G.ops[l].s[q].c[e].base == b)
								G.ops[l].s[q].c[e] = (comp){ t, j, 0, 0 };
				o->dst = t;
				o->mask |= 1u << j;
				for (int q = 0; q < 3 && one && o->op != O_DP; q++)
					if (o->s[q].n) {
						o->s[q].c[j] = o->s[q].c[0];
						o->s[q].n = o->s[q].n <= j ? j + 1 : o->s[q].n;
					}
			}
			/* the others: one move for each value they are from */
			int jump = i < G.nops ? G.ops[i].jump : 0, added = 0;
			for (int j = 0; j < was.n; j++) {
				unsigned m = 0;
				for (int l = 0; l < was.n; l++)
					if (home[l] < 0 && (rd >> l & 1 || was.c[l].base >= 0) && was.c[l].base == was.c[j].base) {
						if (l < j)
							break;
						m |= 1u << l;
					}
				if (home[j] < 0 && m)
					insert_op(i + added++, O_MOV, t, m, &was, jump, loc);
			}
			for (int b = 0; b < G.nb && added; b++)
				if (by[b] > i)
					by[b] += added;
			i += added;
		}
}

/* A mul (used once) feeding an add, every source fitting mad without extra
 * moves: dest = iA * src1 + iC. Sony writes every mad with rpt_mode=3, for
 * any write mask, so vcg does too. */
/* ---- jumps ------------------------------------------------------------------
 * Both sides of an if are worked out, and O_SEL takes one. When the condition
 * is the same for the whole draw, the instructions only one side needs go in a
 * block of their own right before the first O_SEL that uses them, with a jump
 * over it (Sony's compiler: Jazz2's lighting without water). Whatever is left
 * in the registers of a block that was jumped over is never read. */
#define JUMP_MIN 6 /* a jump and what it needs take about four */
/* and when the condition differs from pixel to pixel: see worth_it */
#define JUMP_MIN_PIXEL 30

/* every value the condition tests is a uniform or worked out from them */
static int same_for_draw(int h)
{
	const cond *c = &G.cn[h];
	if (c->kind == C_CONST)
		return 0;
	if (c->kind == C_LEAF)
		return c->d.base >= 0 && (G.b[c->d.base].kind == B_UNIFORM || G.b[c->d.base].kind == B_LITERAL);
	return same_for_draw(c->a) && same_for_draw(c->b);
}

/* the tests it takes */
static int leaves(int h)
{
	const cond *c = &G.cn[h];
	return c->kind == C_AND || c->kind == C_OR ? leaves(c->a) + leaves(c->b) : 1;
}

static void cond_reads(int h, char *read)
{
	const cond *c = &G.cn[h];
	if (c->kind == C_LEAF && c->d.base >= 0)
		read[c->d.base] = 1;
	else if (c->kind == C_AND || c->kind == C_OR) {
		cond_reads(c->a, read);
		cond_reads(c->b, read);
	}
}

static void val_reads(const val *v, char *read)
{
	for (int j = 0; j < v->n && j < 4; j++)
		if (v->ty == TY_BOOL)
			cond_reads(v->c[j].cn, read);
		else if (v->c[j].base >= 0)
			read[v->c[j].base] = 1;
}

/* the condition all lanes of an O_SEL share, or -1 */
static int one_cond(const irop *o)
{
	int h = -1;
	for (int l = 0; l < 4; l++)
		if (o->mask >> l & 1) {
			if (h >= 0 && o->lc[l] != h)
				return -1;
			h = o->lc[l];
		}
	return h;
}

/* Put what only side (0: s[0], 1: s[1]) of the O_SELs with condition h needs
 * in a block in front of the first of them, op at. Returns its size. */
static int jump_block(int h, int side, int at, char *in, char *read, int *first, int *last, irop *tmp)
{
	int n = 0;
	for (int b = 0; b < G.nb; b++)
		first[b] = -1;
	for (int i = 0; i < G.nops; i++) {
		const irop *o = &G.ops[i];
		in[i] = o->live && !o->jump && o->dst >= 0 && o->op != O_SMP && o->op != O_LDR && o->op != O_IDX &&
		        o->op != O_DSX && o->op != O_DSY && !(o->op == O_SEL && (o->form || one_cond(o) == h));
		if (o->live && o->dst >= 0) {
			if (first[o->dst] < 0)
				first[o->dst] = i;
			last[o->dst] = i;
		}
	}
	for (int changed = 1; changed;) {
		changed = n = 0;
		/* read[b]: something outside the block needs it (1), or the block
		 * writes only some of its lanes (2) */
		memset(read, 0, (size_t)G.nb);
		val_reads(&G.roots[0], read);
		for (int i = 0; i < G.nops; i++) {
			const irop *o = &G.ops[i];
			if (!o->live || in[i])
				continue;
			int sel = o->op == O_SEL, mine = sel && !o->jump && one_cond(o) == h;
			for (int k = 0; k < 3; k++)
				if (!(mine && k == side))
					val_reads(&o->s[k], read);
			for (int l = 0; sel && l < 4; l++)
				if (o->mask >> l & 1)
					cond_reads(o->lc[l], read);
			if (o->dst >= 0)
				read[o->dst] = 1; /* written outside too: not the block's */
		}
		for (int i = G.nops - 1; i >= 0; i--) {
			const irop *o = &G.ops[i];
			if (!in[i])
				continue;
			int ok = !read[o->dst];
			/* what it reads must be there, and still be the same */
			for (int k = 0; k < 3 && ok; k++)
				for (int j = 0; j < o->s[k].n && j < 4 && ok; j++) {
					int b = o->s[k].ty == TY_BOOL ? -1 : o->s[k].c[j].base;
					if (b < 0 || first[b] < 0 || in[last[b]])
						continue;
					ok = last[b] < at && last[b] < i;
				}
			if (o->op == O_SEL && ok) {
				char *r = read + G.nb; /* a second set */
				memset(r, 0, (size_t)G.nb);
				for (int l = 0; l < 4; l++)
					if (o->mask >> l & 1)
						cond_reads(o->lc[l], r);
				for (int b = 0; b < G.nb && ok; b++)
					if (r[b] && first[b] >= 0 && !in[last[b]])
						ok = last[b] < at && last[b] < i;
			}
			if (!ok) {
				in[i] = 0;
				changed = 1;
				val_reads(&o->s[0], read);
				val_reads(&o->s[1], read);
				val_reads(&o->s[2], read);
			}
			n += ok;
		}
	}
	if (n < (same_for_draw(h) ? JUMP_MIN : JUMP_MIN_PIXEL + 2 * leaves(h)))
		return 0;
	int w = 0;
	for (int i = 0; i < at; i++)
		if (!in[i])
			tmp[w++] = G.ops[i];
	for (int i = 0; i < G.nops; i++)
		if (in[i]) {
			tmp[w] = G.ops[i];
			tmp[w++].jump = G.njumps + 1;
		}
	for (int i = at; i < G.nops; i++)
		if (!in[i]) {
			irop *o = &tmp[w++];
			*o = G.ops[i];
			if (o->live && o->op == O_SEL && !o->jump && one_cond(o) == h)
				o->form |= side + 1;
		}
	memcpy(G.ops, tmp, sizeof(irop) * (size_t)G.nops);
	G.jumps[G.njumps].c = h;
	G.apart |= !same_for_draw(h);
	G.jumps[G.njumps++].side = !side;
	return n;
}

/* how often base b is read */
static int reads_of(int b)
{
	int n = 0;
	for (int i = 0; i <= G.nops; i++)
		for (int k = 0; k < (i < G.nops ? 3 : 1); k++) {
			const val *v = i < G.nops ? &G.ops[i].s[k] : &G.roots[0];
			for (int j = 0; j < v->n && j < 4 && (i == G.nops || G.ops[i].live) && v->ty != TY_BOOL; j++)
				n += v->c[j].base == b;
		}
	for (int i = 0; i < G.ncn; i++)
		n += G.cn[i].kind == C_LEAF && G.cn[i].d.base == b ? 100 : 0;
	return n;
}

/* An O_SEL with a side in a block goes away: its result gets the other side's
 * value before the jump, and the block writes over it (Sony's compiler does
 * the same). With both sides in blocks, each writes it. */
static void in_place(int *first, int *last)
{
	for (int at = 0; at < G.nops; at++) {
		const irop o = G.ops[at];
		if (!o.live || o.op != O_SEL || !o.form || o.jump || G.nops + 5 > G.maxops)
			continue;
		int h = one_cond(&o), block[2] = { 0, 0 }, end[2] = { 0, 0 }, start = at, ok = 1;
		for (int k = 0; k < 2; k++)
			for (int j = 0; j < G.njumps && (o.form >> k & 1); j++)
				if (G.jumps[j].c == h && G.jumps[j].side == !k)
					block[k] = j + 1;
		for (int i = at; i >= 0; i--)
			if (G.ops[i].jump && (G.ops[i].jump == block[0] || G.ops[i].jump == block[1]))
				start = i;
		for (int i = 0; i < G.nops; i++)
			for (int k = 0; k < 2; k++)
				if (block[k] && G.ops[i].jump == block[k])
					end[k] = i + 1;
		for (int b = 0; b < G.nb; b++)
			first[b] = -1;
		for (int i = 0; i < G.nops; i++)
			if (G.ops[i].live && G.ops[i].dst >= 0) {
				if (first[G.ops[i].dst] < 0)
					first[G.ops[i].dst] = i;
				last[G.ops[i].dst] = i;
			}
		for (int k = 0; k < 2; k++)
			for (int l = 0; l < 4; l++) {
				int b = o.mask >> l & 1 ? o.s[k].c[l].base : -1;
				/* the default must be there before the jump, the other
				 * value by the end of its block */
				ok &= b < 0 || first[b] < 0 || last[b] < (block[k] ? end[k] : start);
			}
		if (!ok || (!block[0] && !block[1]))
			continue;
		G.ops[at].live = 0;
		for (int k = 0; k < 2; k++) {
			unsigned left = o.mask;
			val v = o.s[k];
			for (int l = 0; l < 4 && block[k]; l++) {
				/* work it out in its place when nothing else reads it */
				int b = left >> l & 1 ? v.c[l].base : -1, n = 0, same = 1, one = 0;
				if (b < 0 || G.b[b].kind != B_TEMP)
					continue;
				unsigned m = 0;
				for (int j = 0; j < 4; j++)
					if ((o.mask >> j & 1) && v.c[j].base == b) {
						n++;
						m |= 1u << j;
						same &= v.c[j].ch == j;
					}
				if (reads_of(b) || !n)
					continue; /* (the O_SEL is not live any more) */
				for (int i = 0; i < G.nops; i++) {
					const irop *w = &G.ops[i];
					if (w->live && w->dst == b) {
						same &= w->jump == block[k] && (w->mask & ~m) == 0;
						one = w->jump == block[k] && n == 1 && w->mask == 1 &&
						      (w->op == O_MUL || w->op == O_ADD || w->op == O_MIN || w->op == O_MAX || w->op == O_MAD ||
						       w->op == O_DP || w->op == O_FRC || w->op == O_RCP || w->op == O_RSQ || w->op == O_EXP ||
						       w->op == O_LOG || w->op == O_LOGA) && first[b] == last[b];
					}
				}
				if (!same && !one)
					continue;
				for (int i = 0; i < G.nops; i++) {
					irop *w = &G.ops[i];
					if (!w->live || w->dst != b)
						continue;
					w->dst = o.dst;
					if (same)
						continue;
					w->mask = 1u << l;
					for (int q = 0; q < 3 && w->op != O_DP; q++)
						if (w->s[q].n) {
							w->s[q].c[l] = w->s[q].c[0];
							w->s[q].n = w->s[q].n <= l ? l + 1 : w->s[q].n;
						}
				}
				left &= ~m;
			}
			if (!left)
				continue;
			int to = start;
			if (block[k])
				for (to = 0; to < G.nops; to++)
					if (G.ops[to].jump == block[k] && (to + 1 == G.nops || G.ops[to + 1].jump != block[k])) {
						to++;
						break;
					}
			insert_op(to, O_MOV, o.dst, left, &v, block[k], o.loc);
			at++;
			start += !block[k];
		}
	}
}

static void find_jumps(void)
{
	int tried[64], nt = 0, sels = 0;
	for (int i = 0; i < G.nops; i++) {
		sels += G.ops[i].live && G.ops[i].op == O_SEL;
		if (G.ops[i].live && (G.ops[i].op == O_IDX || G.ops[i].op == O_LDR))
			return;
	}
	if (!sels || g_no_jumps)
		return;
	char *in = vcg_alloc((size_t)G.nops), *read = vcg_alloc(2 * (size_t)G.nb);
	int *first = vcg_alloc(sizeof(int) * (size_t)G.nb), *last = vcg_alloc(sizeof(int) * (size_t)G.nb);
	irop *tmp = vcg_alloc(sizeof(irop) * (size_t)G.nops);
	/* conditions that are the same for the whole draw first, as those jumps
	 * always pay; of nested ifs the outer one first (its O_SEL is the last),
	 * which leaves out the most. A block doesn't hold another. */
	for (int pixel = 0; pixel < 2 - g_no_pixel_jumps; pixel++)
		for (int i = G.nops - 1; i >= 0; i--) {
			const irop *o = &G.ops[i];
			int h = o->live && o->op == O_SEL && !o->jump ? one_cond(o) : -1, seen = 0;
			if (h < 0 || same_for_draw(h) == pixel)
				continue;
			for (int k = 0; k < nt; k++)
				seen |= tried[k] == h;
			if (seen || nt == 64)
				continue;
			tried[nt++] = h;
			for (int side = 0; side < 2 && G.njumps < 32; side++) {
				int at = 0;
				while (!(G.ops[at].live && G.ops[at].op == O_SEL && !G.ops[at].jump && one_cond(&G.ops[at]) == h))
					at++;
				if (jump_block(h, side, at, in, read, first, last, tmp))
					g_pixel_jumps += pixel;
			}
			i = G.nops; /* they moved */
		}
	if (G.njumps)
		in_place(first, last);
}

static void fuse_mad(void)
{
	for (int i = 0; i < G.nops; i++) {
		irop *a = &G.ops[i];
		if (!a->live || a->op != O_ADD || a->neg)
			continue;
		unsigned msk = a->mask;
		for (int side = 0; side < 2; side++) {
			const val *mv = &a->s[side], *cv = &a->s[1 - side];
			int t = one_base(mv, msk);
			if (t < 0 || G.b[t].kind != B_TEMP || uses_of(t) != a->s[side].n || !is_temp_val(cv, msk) ||
			    table_swz(cv, msk, 32) < 0)
				continue;
			int k;
			for (k = i - 1; k >= 0; k--)
				if (G.ops[k].live && G.ops[k].dst == t)
					break;
			if (k < 0)
				continue;
			irop *m = &G.ops[k];
			if (m->op != O_MUL || m->neg)
				continue;
			/* mv's lanes may be swizzled; compose them onto the mul's sources */
			val s0 = m->s[0], s1 = m->s[1];
			s0.n = s1.n = a->s[0].n;
			for (int l = 0; l < 4; l++)
				if (msk >> l & 1) {
					s0.c[l] = m->s[0].c[mv->c[l].ch];
					s1.c[l] = m->s[1].c[mv->c[l].ch];
				}
			const val *g0 = NULL, *src1 = NULL;
			if (is_temp_val(&s0, msk) && table_swz(&s0, msk, 32) >= 0 && one_base(&s1, msk) >= 0 &&
			    table_swz(&s1, msk, 32) >= 0)
				g0 = &s0, src1 = &s1;
			else if (is_temp_val(&s1, msk) && table_swz(&s1, msk, 32) >= 0 && one_base(&s0, msk) >= 0 &&
			         table_swz(&s0, msk, 32) >= 0)
				g0 = &s1, src1 = &s0;
			if (!g0)
				continue;
			val c = *cv;
			a->op = O_MAD;
			a->s[0] = *g0;
			a->s[1] = *src1;
			a->s[2] = c;
			m->live = 0;
			break;
		}
	}
}

static void count_cond(int h, int *uses)
{
	if ((G.cn[h].kind == C_AND || G.cn[h].kind == C_OR) && !uses[h]++) {
		count_cond(G.cn[h].a, uses);
		count_cond(G.cn[h].b, uses);
	}
}

/* The conditions h[0..n) as a value of 1 or 0 each, and those tested instead,
 * for them and for their opposites. */
static void answer(const int *h, int n, const int *opposite, vcg_loc loc)
{
	int t = new_base(B_TEMP, n, NULL, loc);
	irop *o = add_op(O_SEL, t, (1u << n) - 1, loc);
	o->live = 1;
	o->s[0] = vconst(1, n);
	o->s[1] = vconst(0, n);
	for (int j = 0; j < 4; j++)
		o->lc[j] = j < n ? c_new(G.cn[h[j]].kind, G.cn[h[j]].a, G.cn[h[j]].b, loc) : C_FALSE;
	for (int j = 0; j < 2 * n; j++) {
		cond *c = &G.cn[j < n ? h[j] : opposite[h[j - n]]];
		c->kind = C_LEAF;
		c->d = (comp){ t, j % n, 0, 0 };
		c->cmp = j < n ? CMP_GT : CMP_LE;
		c->half = 1;
	}
}

/* The lanes of one vector's conditions, side by side: where all of them are
 * needed more than once, they are answered together, or what they compare
 * would wait in registers until the last lane's turn. */
static void answer_lanes(const int *h, int n, int *uses, const int *opposite, vcg_loc loc)
{
	int a[4], b[4], all = 1;
	for (int j = 0; j < n; j++) {
		const cond *c = &G.cn[h[j]];
		if ((c->kind != C_AND && c->kind != C_OR) || !uses[h[j]])
			return;
		for (int k = 0; k < j; k++)
			if (h[k] == h[j] || h[k] == opposite[h[j]])
				return;
		a[j] = c->a;
		b[j] = c->b;
		all &= uses[h[j]] > 1;
	}
	answer_lanes(a, n, uses, opposite, loc);
	answer_lanes(b, n, uses, opposite, loc);
	if (all)
		answer(h, n, opposite, loc);
	for (int j = 0; j < n; j++)
		if (all || uses[h[j]] == 1) /* seen */
			uses[h[j]] = uses[opposite[h[j]]] = 0;
}

/* A condition made of others that is needed more than once: worked out once. */
static void answer_once(vcg_loc loc)
{
	int *uses = vcg_alloc(sizeof(int) * (size_t)G.maxc), n = G.ncn, nops = G.nops;
	int *opposite = vcg_alloc(sizeof(int) * (size_t)G.maxc);
	for (int i = 0; i < nops; i++)
		for (int j = 0; G.ops[i].live && G.ops[i].op == O_SEL && j < 4; j++)
			if (G.ops[i].mask >> j & 1)
				count_cond(G.ops[i].lc[j], uses);
	count_cond(G.killc, uses);
	for (int h = 0; h < n; h++)
		if (uses[h])
			opposite[h] = c_not(h, loc);
	for (int h = 0; h < n; h++)
		if (uses[h] && opposite[h] > h && opposite[h] < n && uses[opposite[h]])
			uses[h] = uses[opposite[h]] = uses[h] + uses[opposite[h]];
	for (int i = 0; i < nops && G.tight == 1; i++)
		if (G.ops[i].live && G.ops[i].op == O_SEL && G.ops[i].mask == 0xf) {
			int h[4];
			memcpy(h, G.ops[i].lc, sizeof(h));
			answer_lanes(h, 4, uses, opposite, loc);
		}
	for (int h = 0; h < n; h++)
		if (uses[h] > 1) {
			answer(&h, 1, opposite, loc);
			uses[opposite[h]] = 0;
		}
}

/* The operations in the order the end of the program asks for them: each right
 * before the first one that needs it, and what that one needs before it. A
 * shader that reads twenty texels first, or compares everything with
 * everything, would keep it all in registers. */
static void ask(const comp *c, int *todo, int *n)
{
	int *by = table(22), *done = table(25);
	if (c->base < 0 || !by[c->base] || done[c->base] > 1)
		return;
	/* half done: it needs itself, by way of lanes answered together */
	if (done[c->base] || *n == 8 * G.maxops)
		g_why = WHY_ORDER, vcg_error((vcg_loc){ "?", 0 }, "internal error: no order");
	todo[(*n)++] = by[c->base] - 1;
}

static void ask_cond(int h, int *todo, int *n)
{
	if (G.cn[h].kind == C_LEAF)
		ask(&G.cn[h].d, todo, n);
	else if (G.cn[h].kind != C_CONST) {
		ask_cond(G.cn[h].b, todo, n);
		ask_cond(G.cn[h].a, todo, n);
	}
}

static void ask_val(const val *v, int *todo, int *n)
{
	for (int j = 3; j >= 0; j--)
		if (j < v->n && v->ty == TY_BOOL)
			ask_cond(v->c[j].cn, todo, n);
		else if (j < v->n)
			ask(&v->c[j], todo, n);
}

static void order_by_need(void)
{
	irop *was = vcg_alloc(sizeof(irop) * (size_t)(G.nops + 1));
	int *by = table(22), *done = table(25), *todo = vcg_alloc(sizeof(int) * (size_t)(8 * G.maxops + 64));
	int n = 0, nt = 0;
	memcpy(was, G.ops, sizeof(irop) * (size_t)G.nops);
	CLEAR(by);
	CLEAR(done);
	for (int i = 0; i < G.nops; i++)
		if (was[i].live)
			by[was[i].dst] = i + 1;
	for (int r = G.nroots - 1; r >= 0; r--)
		ask_val(&G.roots[r], todo, &nt);
	ask_cond(G.killc, todo, &nt);
	while (nt) {
		const irop *o = &was[todo[nt - 1]];
		int had = nt;
		if (done[o->dst] == 1) {
			done[o->dst] = 2;
			G.ops[n++] = *o;
		} else if (!done[o->dst]) {
			for (int j = 3; o->op == O_SEL && j >= 0; j--)
				if (o->mask >> j & 1)
					ask_cond(o->lc[j], todo, &nt);
			for (int k = 2; k >= 0; k--)
				ask_val(&o->s[k], todo, &nt);
			done[o->dst] = 1;
			if (nt > had)
				continue;
			done[o->dst] = 2;
			G.ops[n++] = *o;
		}
		nt = had - 1;
	}
	G.nops = n;
}

/* ---- legalising ------------------------------------------------------------ */

static irop *F; /* room for g_maxF */
static int nF, g_maxF;

/* The legal list, for the operations there are. One becomes at most a few
 * moves, a test for each lane and itself. */
static void room_for_code(void)
{
	g_maxF = G.nops * (G.maxb == MOREB && !G.full ? 3 : 24) + 256;
	if (g_maxF > G.maxops * 4)
		g_maxF = G.maxops * 4;
	F = vcg_alloc(sizeof(irop) * (size_t)g_maxF);
}

static irop *emit_op(int op, int dst, unsigned mask, vcg_loc loc)
{
	if (nF == g_maxF)
		TOO_LARGE(loc, "shader too large");
	irop *o = &F[nF++];
	memset(o, 0, sizeof(*o));
	o->op = op;
	o->dst = dst;
	o->mask = mask;
	o->loc = loc;
	o->live = 1;
	return o;
}

/* Pixel shaders: the same constant in every lane of m is read straight from
 * the constant block (Sony: min.f32 i0.x, i0.xyzw, sa40.xxxx), not moved into
 * an internal register first. */
static void one_constant(val *v, unsigned m, vcg_loc loc);

/* Point the constant lanes in m at a literal holding each distinct value
 * once (a broadcast 0.125 is one word read as .xxxx). */
static void literalize(val *v, unsigned m, vcg_loc loc)
{
	float k[4];
	int nk = 0, ch[4];
	for (int i = 0; i < v->n; i++) {
		if (!(m >> i & 1) || v->c[i].base >= 0)
			continue;
		int j;
		for (j = 0; j < nk && k[j] != v->c[i].k; j++)
			;
		if (j == nk)
			k[nk++] = v->c[i].k;
		ch[i] = j;
	}
	if (!nk)
		return;
	int lb = literal(k, nk, loc);
	G.b[lb].used = 1;
	for (int i = 0; i < v->n; i++)
		if ((m >> i & 1) && v->c[i].base < 0) {
			v->c[i].base = lb;
			v->c[i].ch = ch[i];
		}
}

/* Move the masked lanes of v into a fresh temporary (one instruction per
 * source base); returns v with those lanes replaced. */
static val materialize_into(val v, unsigned m, int t, vcg_loc loc)
{
	unsigned done = 0;
	/* constant lanes: special values in one add, others from a literal */
	unsigned cm = 0;
	int special = 1;
	for (int i = 0; i < v.n; i++)
		if ((m >> i & 1) && v.c[i].base < 0) {
			cm |= 1u << i;
			special &= special_char(v.c[i].k) != 0;
		}
	if (cm && !special) {
		literalize(&v, cm, loc);
		cm = 0;
	}
	unsigned rest = m & ~cm;
	if (!G.is_vertex && cm && rest && one_base(&v, rest) >= 0) {
		/* one register's lanes and such constants: times 1 (Sony: mul.f32
		 * i0.xyzw, i0.xyz1, c1.yyyy) */
		irop *o = emit_op(O_MUL, t, m, loc);
		o->s[0] = v;
		o->s[1] = vconst(1, v.n);
		done = m;
	} else if (cm) {
		irop *o = emit_op(O_MOV, t, cm, loc);
		o->s[0] = v;
		done |= cm;
	}
	for (int i = 0; i < v.n; i++) {
		if (!(m >> i & 1) || (done >> i & 1))
			continue;
		int b = v.c[i].base;
		unsigned lm = 0;
		for (int j = i; j < v.n; j++)
			if ((m >> j & 1) && v.c[j].base == b)
				lm |= 1u << j;
		irop *o = emit_op(O_MOV, t, lm, loc);
		o->s[0] = v;
		done |= lm;
	}
	val r = v;
	for (int i = 0; i < v.n; i++)
		if (m >> i & 1) {
			r.c[i].base = t;
			r.c[i].ch = i;
		}
	return r;
}

static val materialize(val v, unsigned m, vcg_loc loc)
{
	return materialize_into(v, m, new_base(B_TEMP, v.n, NULL, loc), loc);
}

/* src1 of mul/add/min/max: one base plus special constants, or only
 * constants (special ones go in the swizzle, others become a literal). */
static int src1_ok(val *v, unsigned m, vcg_loc loc)
{
	int b = -1, nonspecial = 0, nconst = 0;
	for (int i = 0; i < v->n; i++) {
		if (!(m >> i & 1))
			continue;
		if (v->c[i].base < 0) {
			nconst++;
			nonspecial |= !special_char(v->c[i].k);
		} else if (b >= 0 && v->c[i].base != b)
			return 0;
		else
			b = v->c[i].base;
	}
	if (b < 0 && nonspecial) {
		literalize(v, m, loc);
		return 1;
	}
	return !(b >= 0 && nonspecial);
}

/* Broadcast constant src2 from the built-in table: c0.xxxx is 0.0,
 * c12.xxxx 0.5, c1.yyyy 1.0 and c4.xxxx 2.0 (Sony uses all four); -1 if v is
 * not one of those. */
static void one_constant(val *v, unsigned m, vcg_loc loc)
{
	int first = -1;
	for (int l = 0; l < 4; l++)
		if (m >> l & 1) {
			if (l >= v->n || v->c[l].base >= 0 || (first >= 0 && v->c[l].k != v->c[first].k))
				return;
			first = first < 0 ? l : first;
		}
	if (first >= 0 && !G.is_vertex)
		literalize(v, m, loc);
}

static const char *const_name(int k) { return k == 1 ? "c1.yyyy" : k == 4 ? "c4.xxxx" : k == 12 ? "c12.xxxx" : "c0.xxxx"; }
static int const_src2(const val *v, unsigned m)
{
	float k = 0;
	int first = 1;
	for (int i = 0; i < v->n; i++) {
		if (!(m >> i & 1))
			continue;
		if (v->c[i].base >= 0 || (!first && v->c[i].k != k))
			return -1;
		k = v->c[i].k;
		first = 0;
	}
	return k == 0.0f ? 0 : k == 0.5f ? 12 : G.is_vertex ? -1 : k == 1.0f ? 1 : k == 2.0f ? 4 : -1;
}

static int pair_text(char *o, size_t ol, const val *v, unsigned m);
static int src2_ok(const val *v, unsigned m)
{
	char t[200];
	if (const_src2(v, m) >= 0)
		return 1;
	/* another register: its first two channels from an even word on */
	if (!G.is_vertex && pair_text(t, sizeof(t), v, m))
		return 1;
	return is_temp_val(v, m) && table_swz(v, m, 16) >= 0;
}

static int is_identity(const val *v, int n);
static void emit_store(int t, int r, unsigned m, vcg_loc loc);
static int is_rbase(int b)
{
	return b >= 0 && (G.b[b].kind == B_SPILL || G.b[b].kind == B_DTEX || G.b[b].kind == B_PAKEEP);
}
static int in_r(int b) { return b >= 0 && (G.b[b].kind == B_SPILL || G.b[b].kind == B_DTEX); }

/* one base kept in PA or r registers (read like a PA input) */
static int is_pa(const val *v, unsigned m)
{
	int b = one_base(v, m);
	return b >= 0 && (G.b[b].kind == B_INPUT || G.b[b].kind == B_TEXEL || is_rbase(b));
}

static int out_candidate = -1; /* index into G.ops of the op that may write the output as f16 */

/* an operand of the op that writes the output: in an internal register, or
 * moved there, which takes no more than writing the output on its own */
static int f16_operand(const val *v, unsigned m)
{
	int b = only_base(v, m);
	return b == -2 || (b >= 0 && (G.b[b].kind == B_TEMP || G.b[b].kind == B_INPUT || G.b[b].kind == B_TEXEL || is_rbase(b)));
}

static void legal_bin(const irop *o, int idx)
{
	val a = o->s[0], b = o->s[1];
	unsigned m = o->mask;
	if (idx == out_candidate && !o->abs[0]) {
		/* Sony: the last op writes the f16 output itself when both sources
		 * can sit in internal registers (SDL texture_f: two packs, mul.f16).
		 * An operand that has to be moved there anyway costs nothing more. */
		if (f16_operand(&a, m) && f16_operand(&b, m)) {
			if (!(is_temp_val(&b, m) && table_swz(&b, m, 16) >= 0) && is_temp_val(&a, m) && table_swz(&a, m, 16) >= 0) {
				val t = a;
				a = b;
				b = t;
			}
			if (!is_temp_val(&b, m) || table_swz(&b, m, 16) < 0)
				b = materialize(b, m, o->loc);
			int t = only_base(&a, m);
			if (t < 0 || G.b[t].kind != B_TEMP || !src1_ok(&a, m, o->loc))
				a = materialize(a, m, o->loc);
			irop *e = emit_op(o->op, -1, m, o->loc);
			e->s[0] = a;
			e->s[1] = b;
			return;
		}
	}
	/* b - a, three lanes, a in an internal register and b in any other: one
	 * mad3 with 1 (Sony: mad3.f32 i1.xyz, i0.111, sa0.xyz, i0.xyz g1neg) */
	int plain = !G.is_vertex && o->op == O_ADD && o->neg && !o->abs[0] && m == 7 && is_temp_val(&a, m) &&
	            one_base(&b, m) >= 0 && !is_temp_val(&b, m) && b.c[0].ch % 2 == 0;
	for (int l = 0; l < 3 && plain; l++)
		plain = a.c[l].ch == l && b.c[l].ch == b.c[0].ch + l;
	if (plain) {
		irop *e = emit_op(O_MAD, o->dst, m, o->loc);
		e->s[1] = b;
		e->s[2] = a;
		e->form = 2;
		return;
	}
	if (o->neg || o->abs[0]) {
		if (!src2_ok(&b, m))
			one_constant(&b, m, o->loc);
		if (!src2_ok(&b, m))
			b = materialize(b, m, o->loc);
		if (!src1_ok(&a, m, o->loc))
			a = materialize(a, m, o->loc);
	} else if (src2_ok(&b, m) && src1_ok(&a, m, o->loc)) {
		/* as written */
	} else if (src2_ok(&a, m) && src1_ok(&b, m, o->loc)) {
		val t = a;
		a = b;
		b = t;
	} else if (src2_ok(&b, m)) {
		a = materialize(a, m, o->loc);
	} else if (src2_ok(&a, m)) {
		val t = a;
		a = b;
		b = t;
		if (!src1_ok(&a, m, o->loc))
			a = materialize(a, m, o->loc);
	} else if (G.is_vertex && src1_ok(&a, m, o->loc)) {
		/* vertex shaders: keep the operand that fits src1 as it is and move
		 * the other (fewer moves than the fragment rule below) */
		b = materialize(b, m, o->loc);
	} else if (G.is_vertex && !o->neg && src1_ok(&b, m, o->loc)) {
		val t = a;
		a = b;
		b = materialize(t, m, o->loc);
	} else {
		/* neither can be src2: move one into iN, the left one unless only
		 * the right one is a PA input (Sony: texel * uniform moves the texel) */
		if (is_pa(&a, m) || !is_pa(&b, m)) {
			val t = a;
			a = b;
			b = t;
		}
		b = materialize(b, m, o->loc);
		if (!src1_ok(&a, m, o->loc))
			a = materialize(a, m, o->loc);
	}
	irop *e = emit_op(o->op, o->dst, m, o->loc);
	e->s[0] = a;
	e->s[1] = b;
	e->neg = o->neg;
	e->abs[0] = o->abs[0];
}

/* ---- mad ------------------------------------------------------------------- */
/* Two forms. mad.f32 reads s[0] and s[2] from internal registers, any lanes,
 * and s[1] from anywhere. mad2.f32 reads all three from anywhere, s[0] but
 * for uniforms and constants, with few swizzles; of a register that is not
 * internal only two channels. Sony uses mad2 for nearly all single values. */
static const char *const kMad2[3][8] = { { "xxxx", "yyyy", "zzzz", "wwww", "xyzw", "yzxw", "xyww", "zwxy" },
	                                     { "xxxx", "yyyy", "zzzz", "wwww", "xyzw", "xyyz", "yyww", "wyzw" },
	                                     { "xxxx", "yyyy", "zzzz", "wwww", "xyzw", "xzww", "xxyz", "xyzz" } };

/* the first channel of the pair v's lanes are in, -1 if they are not in one */
static int pair_start(const val *v, unsigned m)
{
	int e = 4;
	for (int l = 0; l < 4; l++)
		if ((m >> l & 1) && v->c[l].ch < e)
			e = v->c[l].ch;
	e &= ~1;
	for (int l = 0; l < 4; l++)
		if ((m >> l & 1) && v->c[l].ch > e + 1)
			return -1;
	return e;
}

static int mad2_swz(const val *v, unsigned m, int slot, int e)
{
	for (int k = 0; k < 8; k++) {
		int ok = 1;
		for (int l = 0; l < 4 && ok; l++)
			if (m >> l & 1)
				ok = kMad2[slot][k][l] == "xyzw"[v->c[l].ch - e];
		if (ok)
			return k;
	}
	return -1;
}

/* v can be source slot of mad2 as it is, or as a literal */
static int mad2_ok(const val *v, unsigned m, int slot)
{
	int b = one_base(v, m), e;
	if (b < 0) {
		/* the same constant in every lane, or two */
		int same = 1, all = 1, first = -1;
		for (int l = 0; l < 4; l++)
			if (m >> l & 1) {
				first = first < 0 ? l : first;
				all &= v->c[l].base < 0;
				same &= v->c[l].base < 0 && v->c[l].k == v->c[first].k;
			}
		return slot && all && (same || m == 3);
	}
	if (G.b[b].kind == B_TEMP)
		return mad2_swz(v, m, slot, 0) >= 0;
	if (!slot && (G.b[b].kind == B_UNIFORM || G.b[b].kind == B_LITERAL))
		return 0;
	e = pair_start(v, m);
	return e >= 0 && mad2_swz(v, m, slot, e) >= 0;
}

/* moves it takes to bring v's lanes into an internal register */
static int moves(const val *v, unsigned m)
{
	int n = 0;
	for (int l = 0; l < 4; l++) {
		int first = m >> l & 1;
		for (int j = 0; j < l; j++)
			first &= !((m >> j & 1) && (v->c[j].base < 0 ? -1 : v->c[j].base) == (v->c[l].base < 0 ? -1 : v->c[l].base));
		n += first;
	}
	return n;
}

static int in_i(const val *v, unsigned m) { return is_temp_val(v, m) && table_swz(v, m, 32) >= 0; }
static int mad_src1_ok(const val *v, unsigned m)
{
	/* constants: one for all lanes, or a different one for each from x on, so
	 * that the literal is read as .xxxx or in order */
	int k = 1, same = 1, differ = (m & (m + 1)) == 0;
	for (int l = 0; l < 4; l++)
		for (int j = 0; j <= l; j++)
			if ((m >> l & 1) && (m >> j & 1)) {
				k &= v->c[l].base < 0;
				same &= v->c[l].k == v->c[j].k;
				differ &= j == l || v->c[l].k != v->c[j].k;
			}
	return (k && (same || differ)) || (one_base(v, m) >= 0 && table_swz(v, m, 32) >= 0);
}

static void legal_mad(const irop *o, int idx)
{
	unsigned m = o->mask;
	/* the last one writes the color when all it reads is in internal registers,
	 * or has to be moved there anyway (Sony: mad2.f16 pa0.xz, i0.xxxx, i1.xyzw,
	 * i2.xyzw) */
	for (int w = 0; w < 2 && idx == out_candidate && !o->abs[0] && !o->abs[1] && !o->abs[2]; w++) {
		val s[3] = { o->s[w], o->s[1 - w], o->s[2] };
		int ok = 1;
		for (int k = 0; k < 3; k++) {
			int b = only_base(&s[k], m);
			if (is_temp_val(&s[k], m))
				ok &= mad2_swz(&s[k], m, k, 0) >= 0;
			else
				ok &= b == -2 || (b >= 0 && f16_operand(&s[k], m) && !(k < 2 && mad_src1_ok(&s[k], m)));
		}
		if (!ok)
			continue;
		for (int k = 0; k < 3; k++)
			if (!is_temp_val(&s[k], m))
				s[k] = materialize(s[k], m, o->loc);
		irop *e = emit_op(O_MAD, -1, m, o->loc);
		for (int k = 0; k < 3; k++)
			e->s[k] = s[k];
		e->neg = o->neg;
		e->neg2 = o->neg2;
		e->form = 1;
		return;
	}
	int best = 99, form = 0, swap = 0;
	for (int f = 1; f >= 0; f--)
		for (int w = 0; w < 2; w++) {
			const val *a = &o->s[w], *b = &o->s[1 - w], *c = &o->s[2];
			int n;
			if (f)
				n = (mad2_ok(a, m, 0) ? 0 : moves(a, m)) + (mad2_ok(b, m, 1) ? 0 : moves(b, m)) +
				    (mad2_ok(c, m, 2) ? 0 : moves(c, m));
			else if (o->abs[0] || o->abs[1] || o->abs[2])
				continue;
			else
				n = (in_i(a, m) ? 0 : moves(a, m)) + (mad_src1_ok(b, m) ? 0 : moves(b, m)) + (in_i(c, m) ? 0 : moves(c, m));
			/* as many: the form more hardware runs have seen, for vectors */
			if (n < best || (n == best && !f && form && m & (m - 1)))
				best = n, form = f, swap = w;
		}
	val s[3] = { o->s[swap], o->s[1 - swap], o->s[2] };
	for (int k = 0; k < 3; k++) {
		if (form ? !mad2_ok(&s[k], m, k) : k == 1 ? !mad_src1_ok(&s[k], m) : !in_i(&s[k], m))
			s[k] = materialize(s[k], m, o->loc);
		else if (one_base(&s[k], m) < 0 && !(form && const_src2(&s[k], m) >= 0))
			literalize(&s[k], m, o->loc);
	}
	irop *e = emit_op(O_MAD, o->dst, m, o->loc);
	for (int k = 0; k < 3; k++)
		e->s[k] = s[k];
	e->abs[0] = o->abs[swap];
	e->abs[1] = o->abs[1 - swap];
	e->abs[2] = o->abs[2];
	e->neg = o->neg;
	e->neg2 = o->neg2;
	e->form = form;
}

/* a dot product: one side in an internal register, lanes in order, the other
 * from anywhere (Sony: dp3.f32 i0.x, i0.xyz, sa26.yzw0 rpt_mode=3) */
static int in_order(const val *v, unsigned m)
{
	if (!is_temp_val(v, m))
		return 0;
	for (int l = 0; l < 4; l++)
		if ((m >> l & 1) && v->c[l].ch != l)
			return 0;
	return 1;
}

static void legal_dp(const irop *o)
{
	unsigned m = (1u << o->s[0].n) - 1;
	val a = o->s[0], b = o->s[1];
	int same = same_val(&a, &b);
	if (!in_order(&a, m) && (in_order(&b, m) || (is_pa(&b, m) && !is_pa(&a, m)) || !src1_ok(&b, m, o->loc))) {
		val t = a;
		a = b;
		b = t;
	}
	if (!in_order(&a, m)) {
		a = materialize(a, m, o->loc);
		if (same)
			b = a;
	}
	if (!src1_ok(&b, m, o->loc))
		b = materialize(b, m, o->loc);
	irop *e = emit_op(O_DP, o->dst, o->mask, o->loc);
	e->s[0] = a;
	e->s[1] = b;
}

/* ---- rcp, frc, moves and matrix products --------------------------------- */

static void legal_op(const irop *o, int idx);

/* rcp writes one lane per instruction and reads one channel; a channel past
 * .y of a register that is not i0-i3 is read from 2 words further on (only
 * .x and .y exist there, hardware run 1) */
static void legal_rcp(const irop *o)
{
	for (int l = 0; l < 4; l++)
		if (o->mask >> l & 1) {
			irop *e = emit_op(o->op, o->dst, 1u << l, o->loc);
			e->s[0] = o->s[0];
		}
}

/* frc reads the value as both sources (Sony: frc.f32 pa20.xy, pa20.xyzw,
 * pa20.xyzw); src2 must be an internal register */
static void legal_frc(const irop *o)
{
	if (o->s[1].n) {
		val a = o->s[0], b = o->s[1];
		if (!src2_ok(&b, o->mask))
			b = materialize(b, o->mask, o->loc);
		if (!src1_ok(&a, o->mask, o->loc))
			a = materialize(a, o->mask, o->loc);
		irop *e = emit_op(O_FRC, o->dst, o->mask, o->loc);
		e->s[0] = a;
		e->s[1] = b;
		e->form = 1;
		return;
	}
	val v = o->s[0];
	char t[200];
	if ((!is_temp_val(&v, o->mask) || table_swz(&v, o->mask, 16) < 0) &&
	    (G.is_vertex || !pair_text(t, sizeof(t), &v, o->mask)))
		v = materialize(v, o->mask, o->loc);
	irop *e = emit_op(O_FRC, o->dst, o->mask, o->loc);
	e->s[0] = v;
	e->s[1] = v;
}

/* dsx and dsy too, two lanes at a time, from a register the neighboring
 * pixels can be asked about: an input or an r register (Sony: dsx.f32
 * i0.xy, pa0.xyzw, pa0.xyzw; dsy.f32 i0.zw, pa0.xyxy, pa0.xyxy). From
 * internal registers they gave 0 (hardware run 67). */
static void legal_deriv(const irop *o)
{
	val v = o->s[0];
	int b = one_base(&v, o->mask), direct = b >= 0 && (G.b[b].kind == B_INPUT || in_r(b));
	for (int p = 0; p < 2 && direct; p++) {
		char t[200];
		direct = !(o->mask >> (2 * p) & 3) || pair_text(t, sizeof(t), &v, o->mask & (3u << (2 * p)));
	}
	if (!direct) {
		int t = b >= 0 && G.b[b].kind == B_TEMP && is_identity(&v, v.n) ? b : materialize(v, o->mask, o->loc).c[0].base;
		b = new_base(B_SPILL, v.n, NULL, o->loc);
		emit_store(t, b, o->mask, o->loc);
		v = vbase(b);
	}
	for (int p = 0; p < 2; p++)
		if (o->mask >> (2 * p) & 3) {
			irop *e = emit_op(o->op, o->dst, o->mask & (3u << (2 * p)), o->loc);
			e->s[0] = v;
			e->s[1] = v;
		}
}

/* mul(M, v) not going straight to an output: the sum of the columns of M
 * times the components of v (the columns are gathered with packs) */
static void legal_mdp(const irop *o)
{
	int m = o->mat, R = G.b[m].rows, C = G.b[m].n;
	int terms[4], nt = 0, acc = -1;
	for (int j = 0; j < C; j++)
		if (!(o->s[0].c[j].base < 0 && o->s[0].c[j].k == 0.0f))
			terms[nt++] = j;
	for (int k = 0; k < nt; k++) {
		int j = terms[k];
		val col = vconst(0, R), vb = vconst(0, R);
		for (int r = 0; r < R; r++) {
			col.c[r] = mat_row(m, r, o->loc).c[j];
			vb.c[r] = o->s[0].c[j];
		}
		irop mul;
		memset(&mul, 0, sizeof(mul));
		mul.op = O_MUL;
		mul.mask = (1u << R) - 1;
		mul.dst = k == nt - 1 && acc < 0 ? o->dst : new_base(B_TEMP, R, NULL, o->loc);
		mul.s[0] = col;
		mul.s[1] = vb;
		mul.vout = -1;
		mul.loc = o->loc;
		if (vb.c[0].base < 0 && vb.c[0].k == 1.0f)
			(void)materialize_into(col, mul.mask, mul.dst, o->loc); /* times 1: the column itself */
		else
			legal_bin(&mul, -100);
		if (acc < 0) {
			acc = mul.dst;
			continue;
		}
		irop add = mul;
		add.op = O_ADD;
		add.dst = k == nt - 1 ? o->dst : new_base(B_TEMP, R, NULL, o->loc);
		add.s[0] = vbase(mul.dst);
		add.s[1] = vbase(acc);
		legal_bin(&add, -100);
		acc = add.dst;
	}
}

/* ---- conditions, selects, stores and texture reads (milestone 4) -------- */

/* Which condition each predicate holds at this point of F (-1 none). Only
 * p0 and p1 are used, as in every Sony shader in the test set (and the only
 * negated guards the move and test instructions have are !p0 and !p1). */
static int pcache[2] = { -1, -1 }, pnext;

static void pred_forget(void)
{
	pcache[0] = pcache[1] = -1;
}

/* store lanes m of temporary t into the r-register base r: one move per pair
 * of words (lanes x and y are words n and n+1, z and w words n+2 and n+3) */
static void emit_store(int t, int r, unsigned m, vcg_loc loc)
{
	for (int p = 0; p < 2; p++) {
		unsigned pm = m >> (2 * p) & 3;
		if (!pm)
			continue;
		irop *e = emit_op(O_STORE, r, pm << (2 * p), loc);
		e->s[0] = vbase(t);
		e->off = p;
	}
}

/* Lanes that all come from registers other than i0-i2, into r registers: one
 * move for each pair or lane, not by way of an internal register (Sony:
 * mov.f32 pa0.y, sa20.yyyy). 0 if that takes no less. */
static int move_directly(const val *v, unsigned m, int r, vcg_loc loc)
{
	int moves = 0, packs = 0, pairs = 0;
	unsigned whole = 0;
	for (int l = 0; l < 4; l++) {
		if (!(m >> l & 1))
			continue;
		int b = l < v->n ? v->c[l].base : -1, seen = 0;
		if (b < 0 || !(G.b[b].kind == B_INPUT || G.b[b].kind == B_TEXEL || in_r(b) ||
		               ((G.b[b].kind == B_UNIFORM || G.b[b].kind == B_LITERAL) && !G.far_mode)))
			return 0;
		for (int k = 0; k < l; k++)
			seen |= (m >> k & 1) && v->c[k].base == b;
		packs += !seen;
		pairs += l % 2 == 0 || !(m >> (l - 1) & 1);
		if (l % 2 && (m >> (l - 1) & 1) && v->c[l - 1].base == b && v->c[l - 1].ch % 2 == 0 && v->c[l].ch == v->c[l - 1].ch + 1)
			whole |= 1u << (l / 2);
	}
	for (int l = 0; l < 4; l++)
		moves += (m >> l & 1) && !(l % 2 && (whole >> (l / 2) & 1));
	if (moves >= packs + pairs)
		return 0;
	for (int l = 0; l < 4; l++) {
		unsigned lm = whole >> (l / 2) & 1 ? 3u << l : 1u << l;
		if (!(m >> l & 1) || (l % 2 && (whole >> (l / 2) & 1)))
			continue;
		irop *e = emit_op(O_STORE, r, lm, loc);
		e->s[0] = *v;
		e->off = l / 2;
	}
	return 1;
}

static int emit_cond(int h, vcg_loc loc);

/* the condition h as a float temporary, 1.0 or 0.0, and the leaf "t > 0.5"
 * that stands for it in a chain of tests */
static int float_leaf(int h, vcg_loc loc)
{
	/* when registers are short, the condition before the two temporaries */
	int p = G.tight ? emit_cond(h, loc) : 0, t = new_base(B_TEMP, 1, NULL, loc);
	(void)materialize_into(vconst(0, 1), 1, t, loc);
	val one = materialize(vconst(1, 1), 1, loc);
	if (!G.tight)
		p = emit_cond(h, loc);
	irop *e = emit_op(O_PMOV, t, 1, loc);
	e->s[0] = one;
	e->pred = p + 1;
	if (G.tight) { /* and the result waits in an r register */
		int r = new_base(B_SPILL, 1, NULL, loc);
		emit_store(t, r, 1, loc);
		t = r;
	}
	comp d = { t, 0, 0, 0 };
	return c_leaf(d, CMP_GT, 1, loc);
}

/* An equal condition whose AND and OR nodes all have a leaf on the right,
 * so that it can be tested into one predicate: the left side first, then
 * each right leaf with a test guarded by the predicate (p for AND, !p for
 * OR; Sony's FXAA: !p0 tst.sub.f32 p0, ...). A right side that is not a leaf
 * is swapped to the left, or computed first as a float. */
static int chainify(int h, vcg_loc loc)
{
	int k = G.cn[h].kind;
	if (k == C_CONST || k == C_LEAF)
		return h;
	int a = G.cn[h].a, b = G.cn[h].b;
	if (G.cn[b].kind != C_LEAF) {
		if (G.cn[a].kind == C_LEAF) {
			int x = a;
			a = b;
			b = x;
		} else
			b = float_leaf(b, loc);
	}
	a = chainify(a, loc);
	int r = c_new(k, a, b, loc);
	return r;
}

static void emit_tst(int leaf, int p, int guard, vcg_loc loc)
{
	comp d = G.cn[leaf].d;
	val v = vconst(0, 1);
	v.c[0] = d;
	/* the value tested is read as src1 of tst: an internal register (any
	 * lane, chan_cc) or a PA or r register pair (Sony: pa, r and i); uniforms
	 * and literals too in pixel shaders (Sony: tst.sub.f32 p0, sa4, ...),
	 * vertex shaders move them into an internal register first */
	if (G.is_vertex && (G.b[d.base].kind == B_UNIFORM || G.b[d.base].kind == B_LITERAL))
		v = materialize(v, 1, loc);
	irop *e = emit_op(O_TST, -3, 1, loc);
	e->s[0] = v;
	e->cmp = G.cn[leaf].cmp;
	e->half = G.cn[leaf].half;
	e->pdst = p;
	e->pred = guard;
}

static void emit_chain(int h, int p, vcg_loc loc)
{
	if (G.cn[h].kind == C_LEAF) {
		emit_tst(h, p, 0, loc);
		return;
	}
	emit_chain(G.cn[h].a, p, loc);
	emit_tst(G.cn[h].b, p, G.cn[h].kind == C_AND ? p + 1 : -(p + 1), loc);
}

/* test condition h into predicate p (-1: either) and return it */
static int emit_cond_p(int h, int want, vcg_loc loc)
{
	for (int p = 0; p < 2; p++)
		if (pcache[p] == h && (want < 0 || want == p))
			return p;
	if (c_is_const(h))
		vcg_error(loc, "internal error: testing a constant condition");
	int hh = chainify(h, loc);
	int p = want >= 0 ? want : pnext;
	pnext = p ^ 1;
	emit_chain(hh, p, loc);
	pcache[p] = h;
	return p;
}

static int emit_cond(int h, vcg_loc loc) { return emit_cond_p(h, -1, loc); }

/* the jump over block j, or its end */
static void emit_jump(int j, int *before, vcg_loc loc)
{
	if (j) {
		int p = emit_cond(G.jumps[j - 1].c, loc);
		irop *e = emit_op(O_BR, -3, 0, loc);
		e->pred = G.jumps[j - 1].side ? -(p + 1) : p + 1;
		before[0] = pcache[0];
		before[1] = pcache[1];
		return;
	}
	emit_op(O_LAB, -3, 0, loc);
	for (int p = 0; p < 2; p++)
		if (pcache[p] != before[p])
			pcache[p] = -1; /* set in the block, which may not have run */
}

static int movsrc_text(char *o, size_t ol, const val *v, unsigned m);
/* 1 or 0 for special constants all alike in the lanes of m, else -1 */
static int zero_one(const val *v, unsigned m)
{
	int r = -1;
	for (int l = 0; l < 4; l++)
		if (m >> l & 1) {
			if (v->c[l].base >= 0 || (v->c[l].k != 0.0f && v->c[l].k != 1.0f) || (r >= 0 && r != (int)v->c[l].k))
				return -1;
			r = (int)v->c[l].k;
		}
	return r;
}

/* All lanes in one instruction: every condition is x < 0 or every one x >= 0,
 * and the values are 1 and 0, or both already in internal registers. */
static int legal_cmov(const irop *o)
{
	unsigned m = o->mask;
	val d = vconst(0, 4), a = o->s[0], b = o->s[1];
	int cmp = -1, lanes = 0, z = zero_one(&a, m), y = zero_one(&b, m);
	for (int l = 0; l < 4; l++) {
		if (!(m >> l & 1))
			continue;
		const cond *c = &G.cn[o->lc[l]];
		if (c->kind != C_LEAF || c->half || (c->cmp != CMP_LT && c->cmp != CMP_GE) || (cmp >= 0 && cmp != c->cmp))
			return 0;
		cmp = c->cmp;
		d.c[l] = c->d;
		lanes++;
	}
	int ready = is_temp_val(&d, m);
	for (int l = 0; l < 4 && ready; l++)
		ready = !(m >> l & 1) || d.c[l].ch == l;
	if (!ready && lanes < 2)
		return 0;
	if (z < 0 || y < 0) {
		/* the same swizzle reads both */
		if (!is_temp_val(&a, m) || !is_temp_val(&b, m) || table_swz(&a, m, 16) < 0)
			return 0;
		for (int l = 0; l < 4; l++)
			if ((m >> l & 1) && a.c[l].ch != b.c[l].ch)
				return 0;
	}
	if (!ready)
		d = materialize(d, m, o->loc);
	irop *e = emit_op(O_CMOV, o->dst, m, o->loc);
	e->s[0] = cmp == CMP_LT ? a : b;
	e->s[1] = cmp == CMP_LT ? b : a;
	e->s[2] = d;
	return 1;
}

/* d = c ? a : b: b into d, then a predicated move of a for each condition */
static void legal_sel(const irop *o)
{
	unsigned m = o->mask, done = 0;
	/* a condition takes two temporaries of its own: when registers are short,
	 * the first is worked out before the values are there */
	for (int l = 0; G.tight && l < 4; l++)
		if (m >> l & 1) {
			(void)emit_cond(o->lc[l], o->loc);
			break;
		}
	if (o->form) {
		/* one condition for all lanes, and a side that may not be there: it
		 * is only read when the condition says so */
		int first = o->form == 2 ? 0 : 1;
		if (o->form != 3)
			(void)materialize_into(o->s[first], m, o->dst, o->loc);
		for (int k = 0; k < 2; k++) {
			val v = o->s[k];
			char t[200];
			int l = 0;
			if (o->form != 3 && k == first)
				continue;
			while (!(m >> l & 1))
				l++;
			if (!movsrc_text(t, sizeof(t), &v, m))
				one_constant(&v, m, o->loc);
			int p = emit_cond(o->lc[l], o->loc), from = nF;
			if ((!is_temp_val(&v, m) || table_swz(&v, m, 16) < 0) && !movsrc_text(t, sizeof(t), &v, m))
				v = materialize(v, m, o->loc);
			irop *e = emit_op(O_PMOV, o->dst, m, o->loc);
			e->s[0] = v;
			for (int i = from; i < nF; i++)
				F[i].pred = k ? -(p + 1) : p + 1;
		}
		return;
	}
	if (!G.is_vertex && !G.tight && legal_cmov(o))
		return;
	(void)materialize_into(o->s[1], m, o->dst, o->loc);
	for (int l = 0; l < 4; l++) {
		if (!(m >> l & 1) || (done >> l & 1))
			continue;
		unsigned mh = 0;
		for (int j = l; j < 4; j++)
			if ((m >> j & 1) && o->lc[j] == o->lc[l])
				mh |= 1u << j;
		done |= mh;
		val tv = o->s[0];
		int p = G.tight ? emit_cond(o->lc[l], o->loc) : 0;
		char t[200];
		if (!G.is_vertex && !movsrc_text(t, sizeof(t), &tv, mh))
			one_constant(&tv, mh, o->loc);
		if ((!is_temp_val(&tv, mh) || table_swz(&tv, mh, 16) < 0) && (G.is_vertex || !movsrc_text(t, sizeof(t), &tv, mh)))
			tv = materialize(tv, mh, o->loc);
		if (!G.tight)
			p = emit_cond(o->lc[l], o->loc);
		irop *e = emit_op(O_PMOV, o->dst, mh, o->loc);
		e->s[0] = tv;
		e->pred = p + 1;
	}
}

/* smp2d reads its coordinate from a PA or r register pair (Sony); the texel
 * goes to r registers, and nothing may stay in i0-i2 across the read (Sony
 * keeps values in r there: sharp bilinear, xBR) */
static void legal_smp(const irop *o)
{
	val c = o->s[0], lod = o->s[1];
	unsigned m = (1u << c.n) - 1;
	int b = one_base(&c, m), direct = b >= 0 && (G.b[b].kind == B_INPUT || is_rbase(b)) && c.c[0].ch % 2 == 0;
	for (int l = 1; l < c.n; l++)
		direct &= c.c[l].ch == c.c[0].ch + l;
	if (!direct) {
		int cs = new_base(B_SPILL, c.n, NULL, o->loc);
		if (!move_directly(&c, m, cs, o->loc)) {
			int t = is_temp_val(&c, m) && is_identity(&c, c.n) ? one_base(&c, m) : materialize(c, m, o->loc).c[0].base;
			emit_store(t, cs, m, o->loc);
		}
		c = vbase(cs);
	}
	if (o->off) {
		int ls = new_base(B_SPILL, 1, NULL, o->loc);
		emit_store(materialize(lod, 1, o->loc).c[0].base, ls, 1, o->loc);
		lod = vbase(ls);
	}
	irop *e = emit_op(O_SMP, o->dst, 0xf, o->loc);
	e->s[0] = c;
	e->off = o->off;
	if (o->off)
		e->s[1] = lod;
	e->smp = o->smp;
	emit_op(O_SPEC, -3, 0, o->loc);
	pred_forget();
}

/* Load what wanted[] marks and is not loaded yet, before op next is legalised,
 * and with it what the ops after that will need, up to 32 words: every group
 * costs a wait. */
static void want_uniforms(int *wanted, int next, vcg_loc loc)
{
	int words = 0, any = 0;
	if (!G.far_mode)
		return;
	for (int i = G.mem0; i < G.mem1; i++)
		any |= !G.b[i].loaded && wanted[i];
	if (!any)
		return;
	for (int j = next;; j++) {
		for (int i = G.mem0; i < G.mem1; i++)
			if (!G.b[i].loaded && wanted[i]) {
				emit_op(O_LDR, i, (1u << G.b[i].n) - 1, loc);
				G.b[i].loaded = 1;
				words += 4;
			}
		while (j < G.nops && !G.ops[j].live)
			j++;
		if (j >= G.nops || words >= 32)
			break;
		mark_op(&G.ops[j], wanted);
	}
	emit_op(O_SPEC, -3, 0, loc);
	pred_forget();
}

/* Elements whose place is known when the shader runs: op i, and the ones after
 * it with the same index, so that they share the address and the wait. */
static void legal_index(int i)
{
	const irop *o = &G.ops[i];
	int stride[3], addr[3], na = 0;
	/* the addresses, then the loads: nothing may come between a load and its
	 * wait but loads */
	for (int j = i; j < 2 * G.nops; j++) {
		if (j == G.nops)
			j += i;
		int load = j >= G.nops;
		const irop *q = &G.ops[j % G.nops];
		if (!q->live || q->op != O_IDX || G.b[q->dst].loaded || !same_comp(&q->s[0].c[0], &o->s[0].c[0]))
			continue;
		int st = G.b[q->mat].n >= 3 ? 16 : 4 * G.b[q->mat].n, k = 0;
		while (k < na && stride[k] != st)
			k++;
		if (!load && k == na) {
			val v = q->s[0];
			if (one_base(&v, 1) < 0)
				v = materialize(v, 1, q->loc);
			int a = new_base(B_SPILL, 1, NULL, q->loc);
			irop *u = emit_op(O_U16, a, 1, q->loc);
			u->s[0] = v;
			irop *d = emit_op(O_ADDR, a, 1, q->loc);
			d->s[0] = vbase(a);
			d->off = st;
			stride[na] = st;
			addr[na++] = a;
		}
		if (!load)
			continue;
		irop *e = emit_op(O_LDR, q->dst, q->mask, q->loc);
		e->s[0] = vbase(addr[k]);
		e->at = addr[k] + 1;
		e->mat = q->mat;
		e->off = q->off;
		G.b[q->dst].loaded = 1;
	}
	emit_op(O_SPEC, -3, 0, o->loc);
	pred_forget();
}

static void op_uniforms(int i)
{
	int *wanted = table(5);
	if (!G.far_mode)
		return;
	memset(wanted + G.mem0, 0, sizeof(int) * (size_t)(G.mem1 - G.mem0));
	mark_op(&G.ops[i], wanted);
	want_uniforms(wanted, i + 1, G.ops[i].loc);
}

static void val_uniforms(const val *v, int cond, vcg_loc loc)
{
	int *wanted = table(6);
	if (!G.far_mode)
		return;
	memset(wanted + G.mem0, 0, sizeof(int) * (size_t)(G.mem1 - G.mem0));
	mark_val(v, wanted);
	mark_cond(cond, wanted);
	want_uniforms(wanted, G.nops, loc);
}

static void legal_op(const irop *o, int idx)
{
	switch (o->op) {
	case O_DP:
		legal_dp(o);
		return;
	case O_MAD: {
		if (!G.is_vertex) {
			legal_mad(o, idx);
			return;
		}
		/* the first and third sources must be internal registers; a temporary
		 * moved to r registers since fusion is moved back */
		val s0 = o->s[0], s2 = o->s[2];
		if (!is_temp_val(&s0, o->mask) || table_swz(&s0, o->mask, 32) < 0)
			s0 = materialize(s0, o->mask, o->loc);
		if (!is_temp_val(&s2, o->mask) || table_swz(&s2, o->mask, 32) < 0)
			s2 = materialize(s2, o->mask, o->loc);
		irop *e = emit_op(O_MAD, o->dst, o->mask, o->loc);
		e->s[0] = s0;
		e->s[1] = o->s[1];
		e->s[2] = s2;
		return;
	}
	case O_SEL:
		legal_sel(o);
		return;
	case O_SMP:
		legal_smp(o);
		return;
	case O_MOV:
		(void)materialize_into(o->s[0], o->mask, o->dst, o->loc);
		return;
	case O_RCP:
	case O_RSQ:
	case O_EXP:
	case O_LOG:
	case O_LOGA:
		legal_rcp(o);
		return;
	case O_IDX:
		if (!G.b[o->dst].loaded)
			legal_index(idx);
		return;
	case O_FRC:
		legal_frc(o);
		return;
	case O_DSX:
	case O_DSY:
		legal_deriv(o);
		return;
	case O_MDP:
		legal_mdp(o);
		return;
	default:
		legal_bin(o, idx);
	}
}

/* Three or four values kept in r registers, worked out two at a time, each
 * pair straight into its registers (Sony: add.f32 r0.xy, r0.xyzw, pa2.xyzw;
 * add.f32 r2.xy, pa4.xy00, r2.xyzw), when no source has to be moved for it. */
static int legal_halves(const irop *o)
{
	int mad = o->op == O_MAD, ns = mad ? 3 : 2;
	irop h[2];
	if (G.is_vertex || (!mad && o->op != O_MUL && o->op != O_ADD && o->op != O_MIN && o->op != O_MAX))
		return 0;
	for (int p = 0; p < 2; p++) {
		h[p] = *o;
		h[p].mask = o->mask >> (2 * p) & 3;
		h[p].off = p;
		if (h[p].mask != 1 && h[p].mask != 3)
			return 0;
		for (int k = 0; k < ns; k++) {
			val v = vconst(0, 2);
			for (int l = 0; l < 2; l++)
				v.c[l] = o->s[k].c[2 * p + (h[p].mask >> l & 1 ? l : 0)];
			if (mad ? !mad2_ok(&v, h[p].mask, k) : k == 0 ? one_base(&v, h[p].mask) < 0 : !src2_ok(&v, h[p].mask))
				return 0;
			h[p].s[k] = v;
		}
	}
	for (int p = 0; p < 2; p++) {
		irop *e = emit_op(o->op, o->dst, h[p].mask, o->loc);
		*e = h[p];
		e->live = 1;
		e->form = mad;
		for (int k = 0; k < ns; k++)
			if (one_base(&e->s[k], e->mask) < 0 && const_src2(&e->s[k], e->mask) < 0)
				literalize(&e->s[k], e->mask, o->loc);
	}
	return 1;
}

/* an op whose result was moved to r registers: computed into an internal
 * register, then stored */
static void legal_top(const irop *o, int idx)
{
	/* one or two values go there straight from the instruction */
	int straight = !G.is_vertex && !(o->mask & ~3u) &&
	               (o->op == O_MUL || o->op == O_ADD || o->op == O_MIN || o->op == O_MAX || o->op == O_MAD || o->op == O_DP ||
	                o->op == O_FRC || o->op == O_RCP || o->op == O_RSQ || o->op == O_EXP || o->op == O_LOG || o->op == O_LOGA);
	int kept = o->dst >= 0 && (G.b[o->dst].kind == B_SPILL || G.b[o->dst].once);
	if (kept && !straight && legal_halves(o))
		return;
	if (!G.is_vertex && o->op == O_MOV && in_r(o->dst) && move_directly(&o->s[0], o->mask, o->dst, o->loc))
		return;
	if (kept && !straight) {
		irop c = *o;
		c.dst = new_base(B_TEMP, G.b[o->dst].n, NULL, o->loc);
		legal_op(&c, idx);
		emit_store(c.dst, o->dst, o->mask, o->loc);
		return;
	}
	legal_op(o, idx);
}

/* ---- text ---------------------------------------------------------------- */

typedef struct {
	char *s;
	size_t len, cap;
} sbuf;

static void sb(sbuf *b, const char *fmt, ...)
{
	va_list ap;
	char tmp[512];
	va_start(ap, fmt);
	int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if (b->len + (size_t)n + 1 > b->cap) {
		b->cap = (b->len + (size_t)n + 1) * 2;
		b->s = realloc(b->s, b->cap);
	}
	memcpy(b->s + b->len, tmp, (size_t)n + 1);
	b->len += (size_t)n;
}

static void mask_str(char *o, unsigned m)
{
	int k = 0;
	for (int i = 0; i < 4; i++)
		if (m >> i & 1)
			o[k++] = "xyzw"[i];
	o[k] = 0;
}

/* fill lanes outside the mask with the nearest masked lane's letter */
static void fill(char *s, unsigned m)
{
	char last = 0;
	for (int i = 0; i < 4; i++)
		if (m >> i & 1) {
			last = s[i];
			break;
		}
	for (int i = 0; i < 4; i++) {
		if (m >> i & 1)
			last = s[i];
		else
			s[i] = last;
	}
	s[4] = 0;
}

static void regname(char *o, size_t ol, int b)
{
	if (G.b[b].kind == B_TEMP)
		snprintf(o, ol, "i%d", G.b[b].reg);
	else if (in_r(b))
		snprintf(o, ol, "r%d", G.b[b].reg);
	else
		snprintf(o, ol, "%s", G.b[b].name);
}

/* free swizzle text for src1 (constants as 0 1 2 h) */
static void free_swz(char *o, const val *v, unsigned m)
{
	for (int i = 0; i < 4; i++)
		o[i] = (m >> i & 1) ? (v->c[i].base < 0 ? (char)special_char(v->c[i].k) : "xyzw"[v->c[i].ch]) : 0;
	fill(o, m);
}

/* (src1, src2).sel source pair of a pack from one base */
static void pack_src(char *o, size_t ol, const val *v, unsigned m)
{
	int b = one_base(v, m);
	char sel[5], r[40];
	for (int i = 0; i < 4; i++)
		sel[i] = (m >> i & 1) ? "xyzw"[v->c[i].ch] : 0;
	fill(sel, m);
	if (G.is_vertex) /* Sony's vertex shaders: pack.f32.f32 i0.xyz, (pa0, pa2).xyzx */
		for (int i = 0; i < 4; i++)
			if (!(m >> i & 1))
				sel[i] = 'x';
	regname(r, sizeof(r), b);
	if (G.b[b].kind == B_TEMP)
		snprintf(o, ol, "(%s, #0).%s", r, sel);
	else if (in_r(b))
		snprintf(o, ol, "(r%d, r%d).%s", G.b[b].reg, G.b[b].reg + (G.b[b].n > 2 ? 2 : 0), sel);
	else if (G.b[b].n > 2)
		snprintf(o, ol, "(%s, %s+2).%s", r, r, sel);
	else
		snprintf(o, ol, "(%s, %s).%s", r, r, sel);
}

static void vinst_text(char *o, size_t ol, const irop *e);

/* a register of base b, k words further on (NAME+k) */
static void reg_off(char *o, size_t ol, int b, int k)
{
	char r[64];
	if (in_r(b)) {
		snprintf(o, ol, "r%d", G.b[b].reg + k);
		return;
	}
	regname(r, sizeof(r), b);
	if (k)
		snprintf(o, ol, "%s+%d", r, k);
	else
		snprintf(o, ol, "%s", r);
}

static void inst_text(char *o, size_t ol, const irop *e)
{
	char d[80], m[8], s1[160], s2[100], w1[8];
	if (e->dst == DST_VOUT) {
		vinst_text(o, ol, e);
		return;
	}
	mask_str(m, e->mask);
	if (e->dst < 0)
		snprintf(d, sizeof(d), "out");
	else if (in_r(e->dst) || G.b[e->dst].once)
		reg_off(d, sizeof(d), e->dst, 2 * (e->op != O_SMP && e->op != O_LDR ? e->off : 0));
	else
		snprintf(d, sizeof(d), "i%d", G.b[e->dst].reg);
	if (e->pred) {
		/* predicate guard */
		int p = e->pred > 0 ? e->pred - 1 : -e->pred - 1;
		snprintf(o, ol, "%sp%d ", e->pred < 0 ? "!" : "", p);
		size_t k = strlen(o);
		irop c = *e;
		c.pred = 0;
		inst_text(o + k, ol - k, &c);
		return;
	}
	if (e->op == O_MOV) {
		if (one_base(&e->s[0], e->mask) >= 0) {
			pack_src(s1, sizeof(s1), &e->s[0], e->mask);
			snprintf(o, ol, "pack.f32.f32 %s.%s, %s", d, m, s1);
		} else {
			/* only special constants: src1's swizzle supplies them */
			free_swz(w1, &e->s[0], e->mask);
			snprintf(o, ol, "add.f32 %s.%s, %s.%s, c0.xxxx", d, m, d, w1);
		}
		return;
	}
	if (e->op == O_TST) {
		/* (d - 0) or (d - 0.5) tested: c0.x is 0.0 and c12.x 0.5 in the
		 * constant table; s2vscomp compares with that one value, chan_cc
		 * picks the channel of src1 (Sony: ClassiCube's alpha test,
		 * tst.sub.f32 p0, pa6, c12 ... s2vscomp ... chan_cc=1). The sign and
		 * zero tests, combined with AND or OR, give each comparison: Sony
		 * writes < as sign 1 zero 2 AND, > as sign 2 zero 2 AND, <= as sign
		 * 1 zero 1 OR, != as zero 2 AND (ClassiCube, FXAA, xBR). */
		static const int sgn[] = { 1, 2, 2, 1, 0, 0 }, zer[] = { 2, 1, 2, 1, 1, 2 }, and_[] = { 1, 0, 1, 0, 1, 1 };
		int b = e->s[0].c[0].base, ch = e->s[0].c[0].ch, cc;
		char r[96], f[160];
		if (G.b[b].kind == B_TEMP) {
			snprintf(r, sizeof(r), "i%d", G.b[b].reg);
			cc = ch;
		} else {
			reg_off(r, sizeof(r), b, ch & ~1);
			cc = ch & 1;
		}
		f[0] = 0;
		if (sgn[e->cmp])
			snprintf(f + strlen(f), sizeof(f) - strlen(f), " sign_test=%d", sgn[e->cmp]);
		snprintf(f + strlen(f), sizeof(f) - strlen(f), " zero_test=%d%s", zer[e->cmp], and_[e->cmp] ? " crcomb_and" : "");
		if (cc)
			snprintf(f + strlen(f), sizeof(f) - strlen(f), " chan_cc=%d", cc);
		/* s2vscomp only with chan_cc 1-3, as Sony (xBR, FXAA): on channel x
		 * it tested the wrong value in hardware run 19 (LANES) */
		snprintf(o, ol, "tst.sub.f32 p%d, %s, c%d dest_ext%s%s dest_bank=1", e->pdst, r, e->half ? 12 : 0,
		         cc ? " s2vscomp" : "", f);
		return;
	}
	if (e->op == O_KSOP || e->op == O_KOR || e->op == O_KTST) {
		/* Sony's alpha test turns the discard condition in p0 into p1 for
		 * !p1 kill through a u8 test (ClassiCube textured_alpha_none_f,
		 * hand-copied in the shader pack's t_kill_f, hardware run 1 test 16):
		 *   sop2m.add.add rX.y, one, #0 mod1   rX not zero
		 *   !p0 or.u32 rX, zero, #0x0          rX zero where the pixel stays
		 *   tst.fpsub.u8 p1, rX, zero ...      p1: the pixel stays
		 * A kill on a tst.f32 predicate lost kept pixels in runs 18 and 19. */
		char rx[16];
		regname(rx, sizeof(rx), e->op == O_KTST ? e->s[0].c[0].base : e->dst);
		if (e->op == O_KSOP)
			snprintf(o, ol, "sop2m.add.add %s.y, _kmask+2, #0 mod1", rx);
		else if (e->op == O_KOR)
			snprintf(o, ol, "or.u32 %s, _kmask+1, #0x0", rx);
		else
			snprintf(o, ol, "tst.fpsub.u8 p1, %s, _kmask+1 dest_ext zero_test=1 crcomb_and dest_bank=1", rx);
		return;
	}
	if (e->op == O_CMOV) {
		int x = zero_one(&e->s[0], e->mask), y = zero_one(&e->s[1], e->mask), t = one_base(&e->s[2], e->mask);
		if (x >= 0 && y >= 0)
			snprintf(o, ol, "cmov.f32 %s.%s, c%d.xxxx test_hi s2_ext s2_bank=1 s0_n=%d s2_n=%d", d, m, 2 * x,
			         60 + G.b[t].reg, 2 * y);
		else
			snprintf(o, ol, "cmov.f32 %s.%s, i%d.%s test_hi s0_n=%d s2_n=%d", d, m,
			         G.b[one_base(&e->s[0], e->mask)].reg, kSwz4[table_swz(&e->s[0], e->mask, 16)],
			         60 + G.b[t].reg, 60 + G.b[one_base(&e->s[1], e->mask)].reg);
		return;
	}
	if (e->op == O_PMOV) {
		if (!movsrc_text(s1, sizeof(s1), &e->s[0], e->mask))
			vcg_error(e->loc, "internal error: no swizzle for a move");
		snprintf(o, ol, "mov.f32 %s.%s, %s", d, m, s1);
		return;
	}
	if (e->op == O_STORE) {
		/* lanes x and y of the pair, from the internal register's lanes */
		int b = one_base(&e->s[0], e->mask), p = e->off;
		unsigned pm = e->mask >> (2 * p) & 3;
		char rr[64];
		reg_off(rr, sizeof(rr), e->dst, 2 * p);
		if (b < 0 || G.b[b].kind != B_TEMP) { /* see move_directly */
			comp c = e->s[0].c[2 * p + (pm == 2)];
			char from[96];
			reg_off(from, sizeof(from), c.base, c.ch & ~1);
			if (pm == 3)
				snprintf(o, ol, "mov.f32 %s.xy, %s.xyzw", rr, from);
			else
				snprintf(o, ol, "mov.f32 %s.%c, %s.%s", rr, "xy"[pm == 2], from, c.ch & 1 ? "yyyy" : "xxxx");
			return;
		}
		if (pm == 3) {
			/* lanes x and y of the move read the value's two channels */
			val v = e->s[0];
			v.c[0] = e->s[0].c[2 * p];
			v.c[1] = e->s[0].c[2 * p + 1];
			v.n = 2;
			int k = table_swz(&v, 3, 16);
			if (k < 0)
				vcg_error(e->loc, "internal error: no move swizzle for a store");
			snprintf(o, ol, "mov.f32 %s.xy, i%d.%s", rr, G.b[b].reg, kSwz4[k]);
		} else {
			int l = 2 * p + (pm == 2), ch = e->s[0].c[l].ch;
			snprintf(o, ol, "mov.f32 %s.%c, i%d.%c%c%c%c", rr, "xy"[l & 1], G.b[b].reg, "xyzw"[ch], "xyzw"[ch],
			         "xyzw"[ch], "xyzw"[ch]);
		}
		return;
	}
	if (e->op == O_SMP) {
		/* the texel as four f32 words (Sony's sharp bilinear: smp2d.f32
		 * pa2, pa0, sa2, #0) */
		char rd[64], rc[96];
		int b = e->s[0].c[0].base;
		regname(rd, sizeof(rd), e->dst);
		reg_off(rc, sizeof(rc), b, e->s[0].c[0].ch);
		int n = snprintf(o, ol, "smp%dd.f32 %s, %s, %s, ", G.smp[e->smp].cube ? 3 : 2, rd, rc, G.smp[e->smp].name);
		if (e->off)
			snprintf(o + n, ol - (size_t)n, "r%d lod_mode=%d", G.b[e->s[1].c[0].base].reg, e->off);
		else
			snprintf(o + n, ol - (size_t)n, "#0");
		return;
	}
	if (e->op == O_U16) {
		pack_src(s1, sizeof(s1), &e->s[0], 1);
		snprintf(o, ol, "pack.u16.f32 r%d.x, %s", G.b[e->dst].reg, s1);
		return;
	}
	if (e->op == O_ADDR) {
		snprintf(o, ol, "imad.u16.u32 r%d, r%d, #%d, _umem", G.b[e->dst].reg, G.b[e->dst].reg, e->off);
		return;
	}
	if (e->op == O_LDR && e->at) {
		snprintf(o, ol, "load r%d, %s[%d] %d at r%d", G.b[e->dst].reg, G.b[e->mat].name, e->off, G.b[e->dst].n,
		         G.b[e->at - 1].reg);
		return;
	}
	if (e->op == O_LDR) {
		const base *u = &G.b[G.b[e->dst].mem - 1];
		snprintf(o, ol, "load r%d, %s %d", G.b[e->dst].reg, u->name, u->n);
		return;
	}
	if (e->op == O_KILL) {
		snprintf(o, ol, "kill");
		return;
	}
	if (e->op == O_RCP || e->op == O_RSQ || e->op == O_EXP || e->op == O_LOG || e->op == O_LOGA) {
		int l = 0, b, ch;
		while (!(e->mask >> l & 1))
			l++;
		b = e->s[0].c[l].base;
		ch = e->s[0].c[l].ch;
		if (G.b[b].kind == B_TEMP)
			snprintf(s1, sizeof(s1), "i%d.%c", G.b[b].reg, "xyzw"[ch]);
		else {
			char r[96];
			reg_off(r, sizeof(r), b, ch & ~1);
			snprintf(s1, sizeof(s1), "%s.%c", r, "xy"[ch & 1]);
		}
		snprintf(o, ol, "%s.f32.f32 %s.%s, %s%s", op_names[e->op], d, m, s1, e->op == O_LOGA ? " s1mod=2" : "");
		return;
	}
	if (e->op == O_DSX || e->op == O_DSY) {
		if (!pair_text(s1, sizeof(s1), &e->s[0], e->mask))
			vcg_error(e->loc, "internal error: no swizzle for a derivative");
		snprintf(o, ol, "%s.f32 %s.%s, %s, %s", e->op == O_DSX ? "dsx" : "dsy", d, m, s1, s1);
		return;
	}
	if (e->op == O_FRC && !e->form) {
		int b = one_base(&e->s[0], e->mask);
		if (G.b[b].kind != B_TEMP) {
			if (!pair_text(s1, sizeof(s1), &e->s[0], e->mask))
				vcg_error(e->loc, "internal error: no swizzle for frac");
			snprintf(o, ol, "frc.f32 %s.%s, %s, %s", d, m, s1, s1);
			return;
		}
		free_swz(w1, &e->s[0], e->mask);
		snprintf(o, ol, "frc.f32 %s.%s, i%d.%s, i%d.%s", d, m, G.b[b].reg, w1, G.b[b].reg,
		         kSwz4[table_swz(&e->s[1], e->mask, 16)]);
		return;
	}
	if (e->op == O_DP) {
		int nl = e->s[0].n, b = -1;
		for (int l = 0; l < nl; l++)
			b = e->s[1].c[l].base >= 0 ? e->s[1].c[l].base : b;
		free_swz(w1, &e->s[1], (1u << nl) - 1);
		if (nl == 2)
			w1[2] = w1[3] = '0';
		if (b >= 0)
			regname(s1, sizeof(s1), b);
		else
			snprintf(s1, sizeof(s1), "c0");
		snprintf(o, ol, "dp%d.f32 %s.%s, i%d.%s, %s.%s rpt_mode=3", nl == 4 ? 4 : 3, d, m,
		         G.b[one_base(&e->s[0], (1u << nl) - 1)].reg, nl == 2 ? "xy1" : nl == 3 ? "xyz" : "xyzw", s1, w1);
		return;
	}
	if (e->op == O_MAD && e->form == 2) {
		char r[90];
		int g = G.b[one_base(&e->s[2], 7)].reg;
		reg_off(r, sizeof(r), one_base(&e->s[1], 7), e->s[1].c[0].ch);
		snprintf(o, ol, "mad3.f32 %s.%s, i%d.111, %s.xyz, i%d.xyz rpt_mode=3 g1neg", d, m, g, r, g);
		return;
	}
	if (e->op == O_MAD && e->form) {
		char t[3][100];
		for (int k = 0; k < 3; k++) {
			int c = const_src2(&e->s[k], e->mask), b = one_base(&e->s[k], e->mask), at = 0;
			char r[90];
			if (b < 0) {
				snprintf(t[k], sizeof(t[k]), "%s", const_name(c));
				continue;
			}
			if (G.b[b].kind == B_TEMP)
				snprintf(r, sizeof(r), "i%d", G.b[b].reg);
			else {
				at = pair_start(&e->s[k], e->mask);
				reg_off(r, sizeof(r), b, at);
			}
			snprintf(t[k], sizeof(t[k]), "%s.%s", r, kMad2[k][mad2_swz(&e->s[k], e->mask, k, at)]);
		}
		if (e->dst == -1)
			snprintf(o, ol, "mad2.f16 out.xz, %s, %s, %s", t[0], t[1], t[2]);
		else
			snprintf(o, ol, "mad2.f32 %s.%s, %s, %s, %s", d, m, t[0], t[1], t[2]);
		if (e->abs[0])
			snprintf(o + strlen(o), ol - strlen(o), " s0abs");
		if (e->neg || e->abs[1])
			snprintf(o + strlen(o), ol - strlen(o), " s1mod=%d", !!e->neg + 2 * !!e->abs[1]);
		if (e->neg2 || e->abs[2])
			snprintf(o + strlen(o), ol - strlen(o), " s2mod=%d", !!e->neg2 + 2 * !!e->abs[2]);
		return;
	}
	if (e->op == O_MAD) {
		char g0[40], g1[40], sr[64];
		unsigned k = e->mask;
		regname(g0, sizeof(g0), one_base(&e->s[0], k));
		regname(sr, sizeof(sr), one_base(&e->s[1], k));
		regname(g1, sizeof(g1), one_base(&e->s[2], k));
		snprintf(o, ol, "mad.f32 %s.%s, %s.%s, %s.%s, %s.%s rpt_mode=3", d, m, g0, kSwz4[table_swz(&e->s[0], k, 32)],
		         sr, kSwz4[table_swz(&e->s[1], k, 32)], g1, kSwz4[table_swz(&e->s[2], k, 32)]);
		snprintf(o + strlen(o), ol - strlen(o), "%s%s", e->neg ? " s1neg" : "", e->neg2 ? " g1neg" : "");
		return;
	}
	/* src2: iN with a table swizzle, two channels of another register, or a
	 * built-in constant */
	int b2 = one_base(&e->s[1], e->mask);
	if (b2 >= 0 && G.b[b2].kind != B_TEMP) {
		if (!pair_text(s2, sizeof(s2), &e->s[1], e->mask))
			vcg_error(e->loc, "internal error: no swizzle for a second source");
	} else if (b2 >= 0) {
		char r[16];
		regname(r, sizeof(r), b2);
		snprintf(s2, sizeof(s2), "%s.%s", r, kSwz4[table_swz(&e->s[1], e->mask, 16)]);
	} else
		snprintf(s2, sizeof(s2), "%s", const_name(const_src2(&e->s[1], e->mask)));
	int b1 = one_base(&e->s[0], e->mask), anyb = -1;
	for (int i = 0; i < 4; i++)
		if ((e->mask >> i & 1) && e->s[0].c[i].base >= 0)
			anyb = e->s[0].c[i].base;
	if (b1 < 0)
		b1 = anyb;
	free_swz(w1, &e->s[0], e->mask);
	if (b1 >= 0)
		regname(s1, sizeof(s1), b1);
	else if (b2 >= 0)
		regname(s1, sizeof(s1), b2); /* any register: the swizzle gives constants */
	else
		snprintf(s1, sizeof(s1), "c0");
	snprintf(o, ol, "%s.%s %s.%s, %.63s.%s, %.95s", op_names[e->op], e->dst < 0 ? "f16" : "f32", d, m, s1, w1, s2);
	if (e->neg || e->abs[0])
		snprintf(o + strlen(o), ol - strlen(o), " s1mod=%d", !!e->neg + 2 * !!e->abs[0]);
}

/* ---- vertex outputs -------------------------------------------------------- */
/* Outputs are o registers, written two words at a time (.xy), as every Sony
 * vertex shader does: lane x is word n, lane y word n+1. A source that is
 * not an internal register only has .x and .y as src2 (hardware run 1), so
 * such a source is named at the even word where its two channels start
 * (Sony: add.f32 o8.xy, pa8.xyzw, sa16.xyzw; mad.f32 o2.xy, i0.xxxx,
 * sa2.xyzw, i1.zwzw). */

/* lanes off .. off+cnt-1 of v as lanes x (and y) */
static val vshift(const val *v, int off, int cnt)
{
	val r = *v;
	r.n = cnt;
	for (int j = 0; j < 4; j++)
		r.c[j] = v->c[j < cnt ? off + j : off];
	return r;
}

static unsigned lanes(int cnt) { return cnt >= 2 ? 3u : 1u; }

/* v's lanes (mask m) read two neighbouring channels of one base that is not
 * an internal register: "NAME+e.swz" (e even, swz from the 16-entry table on
 * the channels relative to e) */
static int pair_text(char *o, size_t ol, const val *v, unsigned m)
{
	int b = one_base(v, m), e = 4;
	if (b < 0 || G.b[b].kind == B_TEMP)
		return 0;
	for (int l = 0; l < 4; l++)
		if ((m >> l & 1) && v->c[l].ch < e)
			e = v->c[l].ch;
	e &= ~1;
	val rel = *v;
	for (int l = 0; l < 4; l++)
		if (m >> l & 1) {
			if (v->c[l].ch - e > 1)
				return 0;
			rel.c[l].ch = v->c[l].ch - e;
		}
	int k = table_swz(&rel, m, 16);
	if (k < 0)
		return 0;
	char r[96];
	reg_off(r, sizeof(r), b, e);
	snprintf(o, ol, "%s.%s", r, kSwz4[k]);
	return 1;
}

/* a constant in the built-in table that Sony reads in vertex code: 0.0
 * (c0.x), 1.0 (c1.yyyy, SDL color_v's point size) and 0.5 (c12.x) */
static const char *const_mov(const val *v, unsigned m)
{
	float k = 0;
	int first = 1;
	for (int l = 0; l < 4; l++) {
		if (!(m >> l & 1))
			continue;
		if (v->c[l].base >= 0 || (!first && v->c[l].k != k))
			return NULL;
		k = v->c[l].k;
		first = 0;
	}
	return k == 0.0f ? "c0.xxxx" : k == 1.0f ? "c1.yyyy" : k == 0.5f ? "c12.xxxx" : NULL;
}

/* source of a move into an output: an internal register (16-entry table), a
 * built-in constant, or a pair of words of another register */
static int movsrc_text(char *o, size_t ol, const val *v, unsigned m)
{
	int b = one_base(v, m);
	const char *c = const_mov(v, m);
	if (c) {
		snprintf(o, ol, "%s", c);
		return 1;
	}
	if (b >= 0 && G.b[b].kind == B_TEMP) {
		int k = table_swz(v, m, 16);
		if (k < 0)
			return 0;
		snprintf(o, ol, "i%d.%s", G.b[b].reg < 0 ? 0 : G.b[b].reg, kSwz4[k]);
		return 1;
	}
	return pair_text(o, ol, v, m);
}

/* src1 of mul/add/min/max: one base and special constants, free swizzle;
 * two neighbouring channels of a register that is not internal are named at
 * their even word (Sony: sa2.xyzw) */
static int src1_text(char *o, size_t ol, const val *v, unsigned m)
{
	int b = -1;
	for (int l = 0; l < 4; l++)
		if ((m >> l & 1) && v->c[l].base >= 0) {
			if (b >= 0 && v->c[l].base != b)
				return 0;
			b = v->c[l].base;
		} else if ((m >> l & 1) && !special_char(v->c[l].k))
			return 0;
	char w[8];
	if (b < 0) {
		free_swz(w, v, m);
		snprintf(o, ol, "c0.%s", w);
		return 1;
	}
	if (G.b[b].kind != B_TEMP && m == 3 && v->c[0].base == b && v->c[1].base == b && !(v->c[0].ch & 1) &&
	    v->c[1].ch == v->c[0].ch + 1) {
		char r[96];
		reg_off(r, sizeof(r), b, v->c[0].ch);
		snprintf(o, ol, "%s.xyzw", r);
		return 1;
	}
	free_swz(w, v, m);
	if (m == 3 && !strncmp(w, "xy", 2))
		memcpy(w, "xyzw", 4);
	if (G.b[b].kind == B_TEMP)
		snprintf(o, ol, "i%d.%s", G.b[b].reg < 0 ? 0 : G.b[b].reg, w);
	else {
		char r[96];
		regname(r, sizeof(r), b);
		snprintf(o, ol, "%s.%s", r, w);
	}
	return 1;
}

/* src2 of mul/add/min/max writing an output pair */
static int src2_text(char *o, size_t ol, const val *v, unsigned m)
{
	int b = one_base(v, m), c = const_src2(v, m);
	if (c >= 0) {
		snprintf(o, ol, "%s", const_name(c));
		return 1;
	}
	if (b >= 0 && G.b[b].kind == B_TEMP) {
		int k = table_swz(v, m, 16);
		if (k < 0)
			return 0;
		snprintf(o, ol, "i%d.%s", G.b[b].reg < 0 ? 0 : G.b[b].reg, kSwz4[k]);
		return 1;
	}
	return pair_text(o, ol, v, m);
}

/* internal register operand of mad (32-entry table) */
static int g_text(char *o, size_t ol, const val *v, unsigned m)
{
	int b = one_base(v, m), k;
	if (b < 0 || G.b[b].kind != B_TEMP || (k = table_swz(v, m, 32)) < 0)
		return 0;
	snprintf(o, ol, "i%d.%s", G.b[b].reg < 0 ? 0 : G.b[b].reg, kSwz4[k]);
	return 1;
}

/* src1 of mad (32-entry table); another bank is named at the even word its
 * channels start from when they are x, y relative to it */
static int madsrc_text(char *o, size_t ol, const val *v, unsigned m)
{
	int b = one_base(v, m);
	if (b < 0)
		return 0;
	if (G.b[b].kind == B_TEMP)
		return g_text(o, ol, v, m);
	int e = 4;
	for (int l = 0; l < 4; l++)
		if ((m >> l & 1) && v->c[l].ch < e)
			e = v->c[l].ch;
	e &= ~1;
	val rel = *v;
	for (int l = 0; l < 4; l++)
		if (m >> l & 1)
			rel.c[l].ch = v->c[l].ch - e;
	int k = table_swz(&rel, m, 32);
	if (k < 0)
		return 0;
	char r[96];
	reg_off(r, sizeof(r), b, e);
	snprintf(o, ol, "%s.%s", r, kSwz4[k]);
	return 1;
}

static void vout_reg(char *o, size_t ol, int k, int off)
{
	if (off)
		snprintf(o, ol, "%s+%d", G.vo[k].sname, off);
	else
		snprintf(o, ol, "%s", G.vo[k].sname);
}

/* every lane of v (n lanes) reads the same channel of temp t */
static int is_identity(const val *v, int n)
{
	for (int l = 0; l < n; l++)
		if (v->c[l].ch != l)
			return 0;
	return 1;
}

/* Write op o (all lanes go to output k) straight into the output, one
 * instruction per word pair, when its sources fit that form. */
static int try_direct(const irop *o, int k)
{
	const vout *O = &G.vo[k];
	irop half[2];
	int nh = 0;
	char t1[128], t2[128], t3[128];
	if (o->op == O_MDP) {
		/* Sony (ClassiCube): pack.f32.f32 i0.xyz, (pa0, pa2).xyzx;
		 * dp4.f32 o0.x, i0.xyz1, sa0.xyzw rpt=3 */
		int m = o->mat;
		if (G.b[m].n != 4 || G.b[m].rows != O->n)
			return 0;
		val v = o->s[0];
		unsigned var = 0;
		for (int l = 0; l < 4; l++)
			if (v.c[l].base >= 0)
				var |= 1u << l;
		/* the pattern after moving the variable lanes into one register */
		val pat = v;
		int tb = one_base(&v, var);
		int in_temp = tb >= 0 && G.b[tb].kind == B_TEMP;
		for (int l = 0; l < 4; l++)
			if (var >> l & 1)
				pat.c[l].ch = in_temp ? v.c[l].ch : l;
		int ok = 1;
		for (int l = 0; l < 4; l++)
			if (!(var >> l & 1) && !special_char(v.c[l].k))
				ok = 0;
		int e = -1;
		if (ok)
			for (int t = 0; t < 16 && e < 0; t++) {
				int good = 1;
				for (int l = 0; l < 4 && good; l++)
					good = kSwz4[t][l] == ((var >> l & 1) ? "xyzw"[pat.c[l].ch] : special_char(v.c[l].k));
				if (good)
					e = t;
			}
		if (e < 0) {
			v = materialize(v, 0xf, o->loc);
		} else if (!in_temp) {
			v = materialize(v, var, o->loc);
		}
		irop *d = emit_op(O_DP4, DST_VOUT, 1, o->loc);
		d->s[0] = v;
		d->mat = m;
		d->vout = k;
		d->off = 0;
		d->rpt = O->n - 1;
		return 1;
	}
	if (o->op != O_MUL && o->op != O_ADD && o->op != O_MIN && o->op != O_MAX && o->op != O_MAD)
		return 0;
	irop w = *o;
	for (int attempt = 0; attempt < 2; attempt++) {
		nh = 0;
		int ok = 1;
		for (int off = 0; off < O->n && ok; off += 2) {
			int cnt = O->n - off >= 2 ? 2 : 1;
			unsigned m = lanes(cnt);
			irop *h = &half[nh++];
			*h = w;
			h->dst = DST_VOUT;
			h->vout = k;
			h->off = off;
			h->mask = m;
			for (int s3 = 0; s3 < 3; s3++)
				h->s[s3] = vshift(&w.s[s3], off, cnt);
			if (w.op == O_MAD) {
				ok = g_text(t1, sizeof(t1), &h->s[0], m) && madsrc_text(t2, sizeof(t2), &h->s[1], m) &&
				     g_text(t3, sizeof(t3), &h->s[2], m);
				continue;
			}
			if (src1_text(t1, sizeof(t1), &h->s[0], m) && src2_text(t2, sizeof(t2), &h->s[1], m))
				continue;
			if (!w.neg && src1_text(t1, sizeof(t1), &h->s[1], m) && src2_text(t2, sizeof(t2), &h->s[0], m)) {
				val x = h->s[0];
				h->s[0] = h->s[1];
				h->s[1] = x;
				continue;
			}
			ok = 0;
		}
		if (ok) {
			for (int i = 0; i < nh; i++)
				*emit_op(half[i].op, DST_VOUT, half[i].mask, o->loc) = half[i];
			return 1;
		}
		if (attempt || w.op == O_MAD)
			return 0;
		/* move the operand that can't be src1 into an internal register (it
		 * would be moved anyway), keep the other as src1 */
		unsigned full = (1u << O->n) - 1;
		val a = w.s[0], b = w.s[1];
		if (src1_ok(&a, full, o->loc))
			w.s[1] = materialize(b, full, o->loc);
		else if (!w.neg && src1_ok(&b, full, o->loc)) {
			w.s[0] = b;
			w.s[1] = materialize(a, full, o->loc);
		} else
			return 0;
	}
	return 0;
}

/* moves that put output k's value in place, a word pair at a time */
static void emit_out_moves(int k)
{
	vout *O = &G.vo[k];
	char t[128];
	val_uniforms(&O->v, C_FALSE, O->loc);
	if (O->kind == 4) {
		/* A clip distance: the dot product of (d, d, d, d) and (1, 0, 0, 0),
		 * with clip_en and the plane's number. Only this form tells the GPU
		 * to clip, as Sony's shaders do; with a plain move or add it went by
		 * what an earlier vertex left (hardware run 72). */
		static const float one[4] = { 1, 0, 0, 0 };
		val v = O->v;
		if (v.c[0].base < 0 || G.b[v.c[0].base].kind != B_TEMP)
			v = materialize(v, 1, O->loc);
		v = bcast(v, 4, O->loc);
		int lb = literal(one, 4, O->loc);
		G.b[lb].used = 1;
		irop *e = emit_op(O_CLIP, DST_VOUT, 1u << (O->reg & 1), O->loc);
		e->s[0] = v;
		e->mat = lb;
		e->vout = k;
		return;
	}
	for (int off = 0; off < O->n; off += 2) {
		int cnt = O->n - off >= 2 ? 2 : 1;
		unsigned m = lanes(cnt);
		val v = vshift(&O->v, off, cnt);
		if (!movsrc_text(t, sizeof(t), &v, m)) {
			if (all_const(&v)) {
				literalize(&v, m, O->loc);
				if (!movsrc_text(t, sizeof(t), &v, m))
					v = materialize(v, m, O->loc);
			} else
				v = materialize(v, m, O->loc);
		}
		irop *e = emit_op(O_MOV, DST_VOUT, m, O->loc);
		e->s[0] = v;
		e->vout = k;
		e->off = off;
	}
}

static int attr_copy(int k)
{
	const vout *O = &G.vo[k];
	for (int l = 0; l < O->n; l++)
		if (O->v.c[l].base < 0 || G.b[O->v.c[l].base].kind != B_INPUT)
			return 0;
	return 1;
}

static void legal_top(const irop *o, int idx);

static void vertex_legalize(void)
{
	int ready[16], done[16] = { 0 };
	/* the op that may write each output directly: the output's value is that
	 * op's result, whole, and nothing else reads it */
	for (int i = 0; i < G.nops; i++)
		G.ops[i].vout = -1;
	for (int k = 0; k < G.nvo; k++) {
		const val *v = &G.vo[k].v;
		int b = one_base(v, (1u << G.vo[k].n) - 1), def = -1;
		ready[k] = -1;
		for (int l = 0; l < v->n; l++)
			if (v->c[l].base >= 0 && (G.b[v->c[l].base].kind == B_TEMP || in_r(v->c[l].base)))
				for (int i = 0; i < G.nops; i++)
					if (G.ops[i].live && G.ops[i].dst == v->c[l].base && i > ready[k])
						ready[k] = i;
		if (b < 0 || G.b[b].kind != B_TEMP || G.vo[k].kind == 4 || !is_identity(v, G.vo[k].n) || uses_of(b) != G.vo[k].n)
			continue;
		for (int i = 0; i < G.nops; i++)
			if (G.ops[i].live && G.ops[i].dst == b)
				def = def < 0 ? i : -2;
		if (def >= 0 && G.ops[def].mask == (1u << G.vo[k].n) - 1)
			G.ops[def].vout = k;
	}
	/* outputs that need nothing computed first, attribute copies first
	 * (Sony: mov.f32 o4.xy, pa4.xyzw before the position maths) */
	for (int pass = 0; pass < 2; pass++)
		for (int k = 0; k < G.nvo; k++)
			if (ready[k] < 0 && !done[k] && attr_copy(k) == !pass) {
				emit_out_moves(k);
				done[k] = 1;
			}
	for (int i = 0; i < G.nops; i++) {
		irop *o = &G.ops[i];
		if (!o->live)
			continue;
		op_uniforms(i);
		if (o->vout >= 0 && try_direct(o, o->vout))
			done[o->vout] = 1;
		else
			legal_top(o, i);
		for (int k = 0; k < G.nvo; k++)
			if (!done[k] && ready[k] == i) {
				emit_out_moves(k);
				done[k] = 1;
			}
	}
	for (int k = 0; k < G.nvo; k++)
		if (!done[k])
			emit_out_moves(k);
}

/* PA word of attribute base b (4 words per attribute, in the order they are
 * declared) */
static int attr_word(int b)
{
	int k = 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_INPUT && G.b[i].used && G.b[i].order < G.b[b].order)
			k++;
	return 4 * k;
}

/* Sony (ClassiCube): moves of neighbouring attribute words into neighbouring
 * output words become one move with repeats, mov.f32 o4.xy, pa4.xyzw rpt=2 */
static void merge_repeats(void)
{
	int w = 0;
	for (int i = 0; i < nF; i++) {
		irop *e = &F[i];
		if (w > 0) {
			irop *p = &F[w - 1];
			int bp = one_base(&p->s[0], 3), be = one_base(&e->s[0], 3);
			if (p->op == O_MOV && e->op == O_MOV && p->dst == DST_VOUT && e->dst == DST_VOUT && p->mask == 3 &&
			    e->mask == 3 && bp >= 0 && be >= 0 && G.b[bp].kind == B_INPUT && G.b[be].kind == B_INPUT &&
			    p->s[0].c[0].ch % 2 == 0 && p->s[0].c[1].ch == p->s[0].c[0].ch + 1 && e->s[0].c[0].ch % 2 == 0 &&
			    e->s[0].c[1].ch == e->s[0].c[0].ch + 1 && p->rpt < 3) {
				int pd = G.vo[p->vout].reg + p->off, ed = G.vo[e->vout].reg + e->off;
				int ps = attr_word(bp) + p->s[0].c[0].ch, es = attr_word(be) + e->s[0].c[0].ch;
				if (ed == pd + 2 * (p->rpt + 1) && es == ps + 2 * (p->rpt + 1)) {
					p->rpt++;
					continue;
				}
			}
		}
		F[w++] = *e;
	}
	nF = w;
}

static void vinst_text(char *o, size_t ol, const irop *e)
{
	char d[48], m[8], a[128], b[128], c[128];
	vout_reg(d, sizeof(d), e->vout, e->off);
	mask_str(m, e->mask);
	switch (e->op) {
	case O_MOV:
		movsrc_text(a, sizeof(a), &e->s[0], e->mask);
		snprintf(o, ol, "mov.f32 %s.%s, %s", d, m, a);
		break;
	case O_DP4: {
		char pat[5], r[64];
		for (int l = 0; l < 4; l++)
			pat[l] = e->s[0].c[l].base >= 0 ? "xyzw"[e->s[0].c[l].ch] : (char)special_char(e->s[0].c[l].k);
		pat[4] = 0;
		regname(r, sizeof(r), e->mat);
		int tb = 0;
		for (int l = 0; l < 4; l++)
			if (e->s[0].c[l].base >= 0)
				tb = e->s[0].c[l].base;
		snprintf(o, ol, "dp4.f32 %s.x, i%d.%s, %s.xyzw", d, G.b[tb].reg, pat, r);
		break;
	}
	case O_CLIP: {
		const vout *O = &G.vo[e->vout];
		char ch = "xyzw"[e->s[0].c[0].ch], plane[16] = "";
		if (O->index)
			snprintf(plane, sizeof(plane), " clip_n=%d", O->index);
		regname(a, sizeof(a), e->mat);
		snprintf(o, ol, "dp4.f32 o%d.%s, i%d.%c%c%c%c, %.60s.xyzw rpt_mode=3 clip_en%s", O->reg & ~1, m,
		         G.b[e->s[0].c[0].base].reg, ch, ch, ch, ch, a, plane);
		break;
	}
	case O_MAD:
		g_text(a, sizeof(a), &e->s[0], e->mask);
		madsrc_text(b, sizeof(b), &e->s[1], e->mask);
		g_text(c, sizeof(c), &e->s[2], e->mask);
		snprintf(o, ol, "mad.f32 %s.%s, %s, %s, %s rpt_mode=3", d, m, a, b, c);
		break;
	default:
		src1_text(a, sizeof(a), &e->s[0], e->mask);
		src2_text(b, sizeof(b), &e->s[1], e->mask);
		snprintf(o, ol, "%s.f32 %s.%s, %s, %s%s", op_names[e->op], d, m, a, b, e->neg ? " s1mod=1" : "");
	}
	if (e->rpt)
		snprintf(o + strlen(o), ol - strlen(o), " rpt=%d", e->rpt);
}

/* ---- register allocation ---------------------------------------------------- */

/* Linear scan over i0-i3. pack: a temporary with one component may share an
 * internal register with others, each in its own lane (tried only when the
 * plain scan runs out; vertex shaders only). Returns -1, or the instruction
 * where more than four registers would be needed. */
/* Internal registers vcg allocates: i0-i2. No Sony shader in the test set
 * uses i3, and hardware runs 10 and 11 (vertex pack test 22 and probe 27)
 * read back wrong and unstable values from it: the only two shaders that
 * used i3 were the only ones that failed. */
#define NIREG 3

/* dsx and dsy that wait for the neighbors: the thread stops before them */
static int waits(int i)
{
	return G.apart && (F[i].op == O_DSX || F[i].op == O_DSY);
}

static int alloc_try(const val *out, int pack, int *lane)
{
	int *last = table(7);
	for (int i = 0; i < G.nb; i++) {
		last[i] = -1;
		lane[i] = 0;
		if (G.b[i].kind == B_TEMP)
			G.b[i].reg = -1;
	}
	for (int i = 0; i < nF; i++) {
		unsigned rm = F[i].op == O_DP4 || F[i].op == O_DP ? 0xfu : F[i].mask; /* they read all their lanes */
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < 4; j++)
				if ((rm >> j & 1) && F[i].s[k].c[j].base >= 0 && (F[i].op == O_MAD || F[i].op == O_CMOV || k < 2) &&
				    j < F[i].s[k].n)
					last[F[i].s[k].c[j].base] = i;
	}
	for (int j = 0; out && j < out->n; j++)
		if (out->c[j].base >= 0)
			last[out->c[j].base] = nF;
	/* a cmov tests the lanes it writes */
	int *still = table(30);
	CLEAR(still);
	for (int i = 0; i < nF; i++)
		if (F[i].op == O_CMOV) {
			still[F[i].dst] = 1;
			for (int k = 0; k < 3; k++)
				for (int j = 0; j < F[i].s[k].n && j < 4; j++)
					if (F[i].s[k].c[j].base >= 0)
						still[F[i].s[k].c[j].base] = 1;
		}
	int owner[4][4];
	for (int r = 0; r < 4; r++)
		for (int l = 0; l < 4; l++)
			owner[r][l] = -1;
	for (int i = 0; i < nF; i++) {
		for (int r = 0; r < 4; r++)
			for (int l = 0; l < 4; l++)
				if (owner[r][l] >= 0 && last[owner[r][l]] <= i && owner[r][l] != F[i].dst)
					owner[r][l] = -1;
		/* a texture read deschedules the thread: nothing may be held in
		 * i0-i2 across it (Sony keeps such values in r registers) */
		if (F[i].op == O_SMP || F[i].op == O_LDR || F[i].op == O_BR || F[i].op == O_LAB || waits(i))
			for (int r = 0; r < 4; r++)
				for (int l = 0; l < 4; l++)
					if (owner[r][l] >= 0 && last[owner[r][l]] > i)
						return i;
		int t = F[i].dst;
		if (t < 0 || G.b[t].kind != B_TEMP || G.b[t].reg >= 0)
			continue;
		int n = pack && G.b[t].n == 1 && !still[t] ? 1 : 4, r = -1, l = 0;
		if (n == 1) {
			/* a lane next to other single values first, then an empty register */
			for (int pass = 0; pass < 2 && r < 0; pass++)
				for (int rr = 0; rr < NIREG && r < 0; rr++) {
					int used = 0, freel = -1;
					for (int ll = 0; ll < 4; ll++) {
						used += owner[rr][ll] >= 0;
						if (owner[rr][ll] < 0 && freel < 0)
							freel = ll;
					}
					if (freel >= 0 && (pass || used))
						r = rr, l = freel;
				}
		} else
			for (int rr = 0; rr < NIREG && r < 0; rr++) {
				int fr = 1;
				for (int ll = 0; ll < 4; ll++)
					fr &= owner[rr][ll] < 0;
				if (fr)
					r = rr;
			}
		if (r < 0)
			return i;
		for (int ll = l; ll < l + n; ll++)
			owner[r][ll] = last[t] < 0 ? -1 : t;
		G.b[t].reg = r;
		lane[t] = l;
	}
	return -1;
}

static void lane_rewrite(const int *lane)
{
	/* move each single value to its lane: an instruction writing it writes
	 * that lane instead of x, reading its sources' lane x there; readers name
	 * that lane (single values are read as broadcasts, which every swizzle
	 * table has) */
	for (int i = 0; i < nF; i++) {
		irop *e = &F[i];
		if (e->dst >= 0 && G.b[e->dst].kind == B_TEMP && lane[e->dst]) {
			int o = lane[e->dst];
			e->mask <<= o;
			for (int k = 0; k < 3 && e->op != O_DP; k++) {
				e->s[k].c[o] = e->s[k].c[0];
				if (e->s[k].n <= o)
					e->s[k].n = o + 1;
			}
		}
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < 4; j++) {
				int b = e->s[k].c[j].base;
				if (b >= 0 && G.b[b].kind == B_TEMP && lane[b])
					e->s[k].c[j].ch = lane[b];
			}
	}
}

/* ---- fragment programs: legalise, allocate, spill to r registers ---------- */

/* Two single values can share a pair of r registers. For those stored once
 * and read by ordinary instructions: moved[b] is 1 for one that may be in the
 * second register. */
static void may_share(int *moved)
{
	CLEAR(moved);
	for (int b = 0; b < G.nb && G.tight; b++)
		moved[b] = G.b[b].kind == B_SPILL && G.b[b].n == 1;
	for (int i = 0; i < nF; i++) {
		const irop *e = &F[i];
		if (e->dst >= 0 && moved[e->dst])
			moved[e->dst] = e->mask == 1 ? moved[e->dst] + 1 : 0;
		if (e->op == O_DP || e->op == O_STORE || e->op == O_MUL || e->op == O_ADD || e->op == O_MIN || e->op == O_MAX || e->op == O_MAD ||
		    e->op == O_MOV || e->op == O_TST)
			continue;
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < 4; j++)
				if (e->s[k].c[j].base >= 0)
					moved[e->s[k].c[j].base] = 0;
		if (e->at)
			moved[e->at - 1] = 0;
	}
	for (int b = 0; b < G.nb; b++)
		moved[b] = moved[b] == 2;
}

/* b is in the second register of the pair at G.b[b].reg: say so where it is
 * written and read. */
static void to_second(const int *second, val *out)
{
	for (int i = 0; i < nF; i++) {
		irop *e = &F[i];
		if (e->dst >= 0 && second[e->dst]) {
			e->mask = 2;
			for (int k = 0; k < 3 && e->op != O_DP; k++) {
				e->s[k].c[1] = e->s[k].c[0];
				if (e->s[k].n < 2)
					e->s[k].n = 2;
			}
		}
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < 4 && j < e->s[k].n; j++)
				if (e->s[k].c[j].base >= 0 && second[e->s[k].c[j].base])
					e->s[k].c[j].ch = 1;
	}
	for (int j = 0; out && j < out->n; j++)
		if (out->c[j].base >= 0 && second[out->c[j].base])
			out->c[j].ch = 1;
}

/* Give every base kept in r registers (spills, coordinates, dependent
 * texels) its words: 2 for up to two components, 4 otherwise, each starting
 * on an even word (vector operands name even registers). */
static void assign_r(val *out)
{
	int next = 0;
	int *seen = table(8);
	CLEAR(seen);
	for (int i = 0; i < nF; i++) {
		if (F[i].dst >= 0)
			seen[F[i].dst] = 1;
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < F[i].s[k].n && j < 4; j++)
				if (F[i].s[k].c[j].base >= 0)
					seen[F[i].s[k].c[j].base] = 1;
	}
	for (int b = 0; b < G.nb; b++)
		if (seen[b] && in_r(b)) {
			G.b[b].reg = next;
			next += G.b[b].n <= 2 ? 2 : 4;
		}
	/* vertex shaders with few stay as the hardware runs checked them; in a
	 * pixel shader fewer registers let the GPU work on more pixels at once */
	if (next <= 32 && G.is_vertex)
		return;
	/* many: a register is free again after its value's last use. (Not for
	 * the few: those programs stay as the hardware runs checked them.) */
	int *from = table(9), *to = table(10);
	int freeat[128] = { 0 };
	int *share = table(23), *second = table(24), any = 0;
	may_share(share);
	CLEAR(second);
	for (int b = 0; b < G.nb; b++)
		from[b] = -1;
	for (int i = 0; i < nF; i++) {
		if (F[i].dst >= 0) {
			if (from[F[i].dst] < 0)
				from[F[i].dst] = i;
			to[F[i].dst] = i;
		}
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < F[i].s[k].n && j < 4; j++)
				if (F[i].s[k].c[j].base >= 0)
					to[F[i].s[k].c[j].base] = i;
	}
	for (int j = 0; out && j < out->n; j++)
		if (out->c[j].base >= 0)
			to[out->c[j].base] = nF + 1;
	for (int i = 0; i < nF; i++) {
		int b = F[i].dst;
		if (b < 0 || !in_r(b) || from[b] != i)
			continue;
		int n = share[b] ? 1 : G.b[b].n <= 2 ? 2 : 4, r = 0;
		for (;; r += n == 1 ? 1 : 2) {
			int ok = 1;
			for (int k = 0; k < n; k++)
				ok &= r + k < 120 && freeat[r + k] <= i;
			if (ok)
				break;
			if (r >= 120)
				NO_REGS(F[i].loc, "more values live at once than the r registers hold");
		}
		G.b[b].reg = r & ~1;
		any |= second[b] = r & 1;
		for (int k = 0; k < n; k++)
			/* a texel may take the place of its own coordinate (Sony:
			 * smp2d.f32 r0, r0, sa2, #0) */
			freeat[r + k] = to[b] + (to[b] >= nF || F[to[b]].op != O_SMP);
	}
	if (any)
		to_second(second, out);
}

/* The temporary to move to r registers when instruction bad finds i0-i2
 * full: of the evaluated program's (the first nb0 bases, not the legaliser's)
 * the one live across it longest. -1 if there is none. */
static int pick_victim(int nb0, int bad, const val *out)
{
	int *def = table(11), *use = table(12);
	int victim = -1, best = -1;
	for (int t = 0; t < nb0; t++)
		def[t] = use[t] = -1;
	for (int i = 0; i < nF; i++) {
		if (F[i].dst >= 0 && F[i].dst < nb0 && def[F[i].dst] < 0)
			def[F[i].dst] = i;
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < F[i].s[k].n && j < 4; j++)
				if (F[i].s[k].c[j].base >= 0 && F[i].s[k].c[j].base < nb0)
					use[F[i].s[k].c[j].base] = i;
	}
	for (int j = 0; out && j < out->n; j++)
		if (out->c[j].base >= 0 && out->c[j].base < nb0)
			use[out->c[j].base] = nF;
	for (int t = 0; t < nb0; t++) {
		if (G.b[t].kind != B_TEMP || def[t] < 0 || def[t] >= bad || use[t] <= bad)
			continue;
		if (use[t] - def[t] > best) {
			best = use[t] - def[t];
			victim = t;
		}
	}
	return victim;
}

/* Move v to r registers from the next attempt on. A long shader (it shows by
 * the attempts it took so far) moves more at once: whatever is still in the
 * way with those gone. One at a time took 4.5 s on the Vita for eight lights
 * (hardware run 67). One that needed more room moves everything. */
static void spill(int v, int *spilled, int nb0, const val *out, int attempt)
{
	int most = G.maxb != SOMEB ? G.maxb : attempt < 8 ? 1 : 2 * attempt + 1;
	spilled[v] = 1;
	G.b[v].kind = B_SPILL; /* the next attempt sets it again */
	if (most == 1)
		return;
	/* what alloc_try and pick_victim would find one after the other, in one
	 * pass over the program */
	int *last = table(13), *def = table(11), *use = table(12), *has = table(28), own[NIREG];
	CLEAR(has);
	for (int t = 0; t < G.nb; t++)
		last[t] = def[t] = use[t] = -1;
	for (int r = 0; r < NIREG; r++)
		own[r] = -1;
	for (int i = 0; i < nF; i++) {
		unsigned rm = F[i].op == O_DP4 || F[i].op == O_DP ? 0xfu : F[i].mask;
		if (F[i].dst >= 0 && def[F[i].dst] < 0)
			def[F[i].dst] = i;
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < F[i].s[k].n && j < 4; j++)
				if (F[i].s[k].c[j].base >= 0) {
					use[F[i].s[k].c[j].base] = i;
					if ((rm >> j & 1) && (F[i].op == O_MAD || F[i].op == O_CMOV || k < 2))
						last[F[i].s[k].c[j].base] = i;
				}
	}
	for (int j = 0; out && j < out->n; j++)
		if (out->c[j].base >= 0)
			last[out->c[j].base] = use[out->c[j].base] = nF;
	for (int i = 0, n = 1; i < nF; i++) {
		int t = F[i].dst, read = F[i].op == O_SMP || F[i].op == O_LDR || F[i].op == O_BR || F[i].op == O_LAB || waits(i);
		for (int r = 0; r < NIREG; r++)
			if (own[r] >= 0 && last[own[r]] <= i && own[r] != t)
				own[r] = -1;
		for (;;) {
			int full = 1, across = 0, w = -1;
			for (int r = 0; r < NIREG; r++) {
				full &= own[r] >= 0;
				across |= read && own[r] >= 0 && last[own[r]] > i;
			}
			if (!across && !(full && t >= 0 && G.b[t].kind == B_TEMP && !has[t]))
				break;
			for (int r = 0; r < NIREG; r++) {
				int o = own[r];
				if (o < 0 || o >= nb0 || def[o] >= i || use[o] <= i)
					continue;
				if (w < 0 || use[o] - def[o] > use[own[w]] - def[own[w]] ||
				    (use[o] - def[o] == use[own[w]] - def[own[w]] && o < own[w]))
					w = r;
			}
			if (w < 0 || n++ == most)
				return;
			spilled[own[w]] = 1;
			G.b[own[w]].kind = B_SPILL;
			own[w] = -1;
		}
		if (t < 0 || G.b[t].kind != B_TEMP || has[t])
			continue;
		has[t] = 1;
		for (int r = 0; r < NIREG; r++)
			if (own[r] < 0) {
				own[r] = last[t] < 0 ? -1 : t;
				break;
			}
	}
}

/* Vertex programs: legalise and allocate, moving temporaries to r registers
 * one by one while i0-i2 don't hold everything. */
static void vertex_regs(vcg_loc loc)
{
	int nb0 = G.nb, ncn0 = G.ncn;
	base *save = vcg_alloc(sizeof(base) * (size_t)nb0);
	int *spilled = table(14), *lane = table(15);
	room_for_code();
	memcpy(save, G.b, sizeof(base) * (size_t)nb0);
	CLEAR(spilled);
	for (int attempt = 0;; attempt++) {
		G.nb = nb0;
		G.ncn = ncn0;
		memcpy(G.b, save, sizeof(base) * (size_t)nb0);
		for (int i = 0; i < nb0; i++)
			if (spilled[i])
				G.b[i].kind = B_SPILL;
		nF = 0;
		pred_forget();
		pnext = 0;
		vertex_legalize();
		merge_repeats();
		assign_r(NULL);
		if (alloc_try(NULL, 0, lane) < 0)
			return;
		if (alloc_try(NULL, 1, lane) < 0) {
			lane_rewrite(lane);
			return;
		}
		int bad = alloc_try(NULL, 0, lane), v = pick_victim(nb0, bad, NULL);
		if (v < 0 || attempt > 200)
			NO_REGS(bad < nF ? F[bad].loc : loc, "more values live at once than the internal registers i0-i2 hold, "
			                                       "and none can be moved to r registers here");
		spill(v, spilled, nb0, NULL, attempt);
	}
}

/* ---- the entry function -------------------------------------------------------- */

static int sem_input(const char *sem, char *out, size_t ol)
{
	char s[32];
	size_t i;
	for (i = 0; sem[i] && i < sizeof(s) - 1; i++)
		s[i] = (char)((sem[i] >= 'a' && sem[i] <= 'z') ? sem[i] - 32 : sem[i]);
	s[i] = 0;
	if (!strncmp(s, "TEXCOORD", 8) && s[8] >= '0' && s[8] <= '9' && !s[9])
		return snprintf(out, ol, "texcoord%c", s[8]), 1;
	if (!strcmp(s, "COLOR") || !strcmp(s, "COLOR0"))
		return snprintf(out, ol, "color0"), 1;
	if (!strcmp(s, "WPOS"))
		return snprintf(out, ol, "wpos"), 1;
	return 0;
}

static const vcg_func *pick_entry(const vcg_unit *u, const char *name, vcg_loc end)
{
	if (!u->nfuncs)
		vcg_error(end, "no functions in the file");
	for (int i = 0; i < u->nfuncs; i++)
		if (!strcmp(u->funcs[i].name, name ? name : "main"))
			return &u->funcs[i];
	if (!name && u->nfuncs == 1)
		return &u->funcs[0];
	vcg_error(u->funcs[0].loc, "no entry function %s (use -e NAME)", name ? name : "main");
}

static int cmp_order(const void *x, const void *y)
{
	const base *a = &G.b[*(const int *)x], *b = &G.b[*(const int *)y];
	return a->order - b->order;
}

static void upper(char *o, size_t ol, const char *s)
{
	size_t i;
	for (i = 0; s[i] && i + 1 < ol; i++)
		o[i] = (char)((s[i] >= 'a' && s[i] <= 'z') ? s[i] - 32 : s[i]);
	o[i] = 0;
}

/* NAME or NAMEn: the index (no digits: 0), -1 if s is not NAME */
static int sem_index(const char *s, const char *name)
{
	size_t l = strlen(name);
	if (strncmp(s, name, l))
		return -1;
	if (!s[l])
		return 0;
	if (strspn(s + l, "0123456789") != strlen(s + l) || strlen(s + l) > 2)
		return -1;
	return atoi(s + l);
}

/* member j's semantic: its own, or the struct's plus its place (TEXCOORD2 for
 * three members: TEXCOORD2, 3, 4) */
static void member_sem(const vcg_struct *st, int j, const char *sem, char *o, size_t ol)
{
	char s[40];
	upper(s, sizeof(s), sem);
	int first = sem_index(s, "TEXCOORD");
	if (st->m[j].sem[0])
		snprintf(o, ol, "%s", st->m[j].sem);
	else if (first >= 0)
		snprintf(o, ol, "TEXCOORD%d", first + j);
	else if (sem[0] && j == 0)
		snprintf(o, ol, "%s", sem);
	else
		vcg_error(st->loc, "member %s of struct %s needs a semantic", st->m[j].name, st->name);
}

/* an out parameter (or struct member) with semantic sem: a vertex output */
static void add_output(const char *var_name, int member, vcg_type ty, const char *sem, vcg_loc loc)
{
	char s[40];
	int idx;
	upper(s, sizeof(s), sem);
	if (G.nvo == 16)
		vcg_error(loc, "too many outputs");
	vout *O = &G.vo[G.nvo];
	memset(O, 0, sizeof(*O));
	O->loc = loc;
	if (!sem[0])
		vcg_error(loc, "output %s needs a semantic (POSITION, COLOR, TEXCOORD0-9, PSIZE or CLP0-7)", var_name);
	if (ty.arr || ty.rows || ty.base == TY_INT || ty.base == TY_BOOL || ty.base == TY_STRUCT || ty.base == TY_SAMPLER2D ||
	    ty.base == TY_SAMPLER_OTHER || ty.base == TY_VOID)
		vcg_error(loc, "output %s must be float, half or fixed (1-4 components)", var_name);
	if (sem_index(s, "POSITION") == 0) {
		O->kind = 0;
		snprintf(O->sname, sizeof(O->sname), "position");
		if (ty.n != 4)
			vcg_error(loc, "the POSITION output must be a float4");
	} else if (sem_index(s, "COLOR") == 0) {
		O->kind = 1;
		snprintf(O->sname, sizeof(O->sname), "color0");
	} else if ((idx = sem_index(s, "TEXCOORD")) >= 0 && idx <= 9) {
		O->kind = 2;
		O->index = idx;
		snprintf(O->sname, sizeof(O->sname), "texcoord%d", idx);
	} else if (sem_index(s, "PSIZE") == 0) {
		O->kind = 3;
		snprintf(O->sname, sizeof(O->sname), "psize");
		if (ty.n != 1)
			vcg_error(loc, "the PSIZE output is a single float");
	} else if ((idx = sem_index(s, "CLP")) >= 0 && idx <= 7) {
		O->kind = 4;
		O->index = idx;
		snprintf(O->sname, sizeof(O->sname), "clip%d", idx);
		if (ty.n != 1)
			vcg_error(loc, "a clip distance (%s) is a single float", sem);
	} else
		vcg_error(loc, "vertex output semantic %s is not supported (POSITION, COLOR, TEXCOORD0-9, PSIZE, CLP0-7; no "
		               "sample shows COLOR1 or FOG)", sem);
	/* Sony's samples only show texcoords of 2 and 4 components and colors of
	 * 4: smaller ones are filled up */
	O->tn = ty.n;
	O->n = O->kind == 1 ? 4 : O->kind == 2 ? (ty.n <= 2 ? 2 : 4) : ty.n;
	O->member = member;
	for (int k = 0; k < G.nvo; k++)
		if (!strcmp(G.vo[k].sname, O->sname))
			vcg_error(loc, "two outputs use %s", sem);
	snprintf(O->var, sizeof(O->var), "%s", var_name);
	G.nvo++;
}

/* attribute semantic codes from the SDK's SceGxmParameterSemantic (vitasdk
 * headers): POSITION 11, TEXCOORD 14 as in vita-shader-collection's files */
static int attr_semantic(const char *sem, int *index, vcg_loc loc)
{
	static const struct { const char *n; int code; } t[] = {
		{ "POSITION", 11 }, { "TEXCOORD", 14 }, { "NORMAL", 9 }, { "COLOR", 6 }, { "TANGENT", 13 }, { "BINORMAL", 3 },
		{ "BLENDINDICES", 4 }, { "BLENDWEIGHT", 5 }, { "DIFFUSE", 7 }, { "FOGCOORD", 8 }, { "POINTSIZE", 10 },
		{ "PSIZE", 10 }, { "SPECULAR", 12 }, { "ATTR", 1 },
	};
	char s[40];
	*index = 0;
	if (!sem[0])
		return 0;
	upper(s, sizeof(s), sem);
	for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		int idx = sem_index(s, t[i].n);
		if (idx < 0)
			continue;
		if (idx > 15)
			vcg_error(loc, "attribute semantic %s: the index goes up to 15", sem);
		*index = idx;
		return t[i].code;
	}
	vcg_error(loc, "attribute semantic %s is not one the parameter table has", sem);
}

/* a vertex attribute, or a struct of them (named NAME.member) */
static val attribute(const char *name, vcg_type ty, const char *sem, int order, vcg_loc loc)
{
	if (ty.base == TY_STRUCT && !ty.arr) {
		const vcg_struct *st = &G.u->structs[ty.sidx];
		val v = new_agg(A_STRUCT, ty.sidx, st->nm);
		for (int j = 0; j < st->nm; j++) {
			char nm[140];
			snprintf(nm, sizeof(nm), "%s.%s", name, st->m[j].name);
			if (strlen(nm) >= 64)
				vcg_error(loc, "name %s is too long", nm);
			val x = attribute(nm, st->m[j].type, st->m[j].sem, order + j, loc);
			G.ag[v.agg - 1].m[j] = x;
		}
		return v;
	}
	if (ty.arr || ty.rows || ty.base == TY_INT || ty.base == TY_BOOL || ty.base == TY_SAMPLER2D || ty.base == TY_STRUCT ||
	    ty.base == TY_SAMPLER_OTHER)
		vcg_error(loc, "attribute %s must be float, half or fixed with 1-4 components (f32 in memory)", name);
	char nm[64];
	code_name(name, nm, sizeof(nm));
	int b = new_base(B_INPUT, ty.n, nm, loc);
	snprintf(G.b[b].decl, sizeof(G.b[b].decl), "%s", name);
	snprintf(G.b[b].sem, sizeof(G.b[b].sem), "attr");
	G.b[b].order = order;
	G.b[b].asem = attr_semantic(sem, &G.b[b].asemi, loc);
	return vbase(b);
}

/* a fragment shader's input, or a struct of them */
static val varying(const char *name, vcg_type ty, const char *sem, int order, int member, vcg_loc loc)
{
	char hw[16], why[160], nm[140];
	if (ty.base == TY_STRUCT && !ty.arr) {
		const vcg_struct *st = &G.u->structs[ty.sidx];
		val v = new_agg(A_STRUCT, ty.sidx, st->nm);
		for (int j = 0; j < st->nm; j++) {
			char s[40];
			member_sem(st, j, sem, s, sizeof(s));
			snprintf(nm, sizeof(nm), "%s.%s", name, st->m[j].name);
			val x = varying(nm, st->m[j].type, s, order + j, 1, loc);
			G.ag[v.agg - 1].m[j] = x;
		}
		return v;
	}
	if (!sem[0] && !member)
		vcg_error(loc, "input %s needs a semantic (TEXCOORD0-9, COLOR or WPOS) or 'uniform'", name);
	if (!sem_input(sem, hw, sizeof(hw))) {
		snprintf(why, sizeof(why), "semantic %.40s (%.40s) is not a fragment input vcg supports (TEXCOORD0-9, COLOR, WPOS)",
		         sem, name);
		if (member) /* a struct shared with the vertex shader: fine until it is read */
			return bad_val(why);
		vcg_error(loc, "%s", why);
	}
	if (ty.arr || ty.rows || ty.base == TY_INT || ty.base == TY_BOOL || ty.base == TY_STRUCT)
		vcg_error(loc, "input %s must be float, half or fixed (1-4 components)", name);
	for (int j = 0; j < G.nb; j++)
		if (G.b[j].kind == B_INPUT && !strcmp(G.b[j].sem, hw))
			vcg_error(loc, "two inputs use %s", sem);
	code_name(name, nm, 64);
	/* color0 and wpos always have four; the rest is never referenced */
	int b = new_base(B_INPUT, strncmp(hw, "texcoord", 8) ? 4 : ty.n, nm, loc);
	snprintf(G.b[b].sem, sizeof(G.b[b].sem), "%s", hw);
	G.b[b].order = order;
	return bcast(vbase(b), ty.n, loc);
}

/* the entry's out parameter (or result) as outputs, one per member */
static void outputs(const char *name, vcg_type ty, const char *sem, vcg_loc loc)
{
	char u[40];
	int first;
	upper(u, sizeof(u), sem);
	if (ty.arr && ty.base != TY_STRUCT &&
	    ((first = sem_index(u, "CLP")) >= 0 || (first = sem_index(u, "TEXCOORD")) >= 0)) {
		/* float c[3] : CLP0 is CLP0, 1 and 2 */
		vcg_type el = ty;
		el.arr = 0;
		for (int j = 0; j < ty.arr; j++) {
			char s[40];
			snprintf(s, sizeof(s), "%s%d", u[0] == 'C' ? "CLP" : "TEXCOORD", first + j);
			add_output(name, j, el, s, loc);
		}
		return;
	}
	if (ty.base != TY_STRUCT || ty.arr) {
		add_output(name, -1, ty, sem, loc);
		return;
	}
	const vcg_struct *st = &G.u->structs[ty.sidx];
	for (int j = 0; j < st->nm; j++) {
		char s[40];
		member_sem(st, j, sem, s, sizeof(s));
		add_output(name, j, st->m[j].type, s, loc);
	}
}

/* static globals the shader may write, before anything else runs */
static void bind_globals(const vcg_unit *u)
{
	for (int i = 0; i < u->nglobals; i++) {
		const vcg_global *g = &u->globals[i];
		if (!g->is_var && !g->vary)
			continue;
		if (g->vary == 1)
			set_var(g->name, G.is_vertex ? attribute(g->name, g->type, g->sem, 100000 + i, g->loc)
			                             : varying(g->name, g->type, g->sem, 100000 + i, 1, g->loc), g->loc);
		else
			set_var(g->name, g->init ? init_val(g->init, g->type) : zero_val(g->type, g->loc), g->loc);
		G.vars[G.nvars - 1].esc = G.vars[G.nvars - 1].global = 1;
		if (g->vary == 2) {
			if (G.is_vertex)
				outputs(g->name, g->type, g->sem, g->loc);
			G.vars[G.nvars - 1].wmask = ~(uint64_t)0; /* 0 until written */
		}
		G.nglobv = G.nvars;
		G.scope = G.nvars;
	}
	G.scope = 0;
}

/* output O's value from v, the variable (or result) that holds it */
static val output_value(const vout *O, val v)
{
	if (O->member >= 0)
		v = G.ag[v.agg - 1].m[O->member];
	v = bcast(to_float(v, O->loc), O->tn, O->loc);
	for (int l = O->tn; l < O->n; l++) {
		v.c[l] = vconst(O->kind == 1 && l == 3 ? 1.0f : 0.0f, 1).c[0];
		v.n = O->n;
	}
	return v;
}

/* nosched where a value in i0-i3 crosses the next gap, and no more (Sony's
 * vertex shaders, ClassiCube offset_v: the pack before a dp4 into o has no
 * nosched). nosched on instruction g-1 covers the gap after instruction g;
 * the gap after F[0] needs a nop nosched after phas (*nop). */
static void vertex_sched(int *nosched, int *nop)
{
	int wr[4][4];
	for (int r = 0; r < 4; r++)
		for (int l = 0; l < 4; l++)
			wr[r][l] = -1;
	*nop = 0;
	for (int i = 0; i < nF; i++)
		nosched[i] = 0;
	for (int i = 0; i < nF; i++) {
		const irop *e = &F[i];
		unsigned rm = e->op == O_DP4 ? 0xfu : e->mask;
		int ns = e->op == O_MAD ? 3 : e->op == O_MOV || e->op == O_CLIP || e->op == O_RCP || e->op == O_DP4 ? 1 : 2;
		for (int k = 0; k < ns + (e->op == O_PMOV); k++)
			for (int l = 0; l < 4; l++) {
				/* a predicated move also keeps what it would overwrite */
				int keep = k == ns, b = keep ? e->dst : e->s[k].c[l].base;
				if (!(rm >> l & 1) || (!keep && l >= e->s[k].n) || b < 0 || G.b[b].kind != B_TEMP)
					continue;
				int w = wr[G.b[b].reg][keep ? l : e->s[k].c[l].ch];
				for (int g = w; g >= 0 && g < i; g++) {
					if (g == 0)
						*nop = 1;
					else
						nosched[g - 1] = 1;
				}
			}
		if (e->dst >= 0 && G.b[e->dst].kind == B_TEMP)
			for (int l = 0; l < 4; l++)
				if (e->mask >> l & 1)
					wr[G.b[e->dst].reg][l] = i;
	}
}

/* An array of structs: its members, for the assembler to lay out. */
static void struct_line(sbuf *s, const base *b)
{
	const vcg_struct *st = &G.u->structs[b->str - 1];
	sb(s, ".structs %s %d", b->name, b->rows);
	for (int j = 0; j < st->nm; j++) {
		const vcg_type *t = &st->m[j].type;
		int rows = (t->arr ? t->arr : 1) * (t->rows ? t->rows : 1);
		sb(s, " %s:%d", st->m[j].name, t->n);
		if (rows > 1)
			sb(s, "x%d", rows);
	}
	if (strcmp(b->name, b->decl))
		sb(s, " name=%s", b->decl);
	sb(s, "\n");
}

static int cmp_uniform(const void *x, const void *y)
{
	const base *a = &G.b[*(const int *)x], *b = &G.b[*(const int *)y];
	int ka = a->rows || a->n >= 3 ? 4 : a->n, kb = b->rows || b->n >= 3 ? 4 : b->n;
	if (ka != kb)
		return kb - ka;
	return a->order - b->order;
}

/* int uniforms are floats in the parameter table (sceGxmSetUniformDataF sets
 * them); a comment names them for whoever makes up values to test with */
static void whole_names(sbuf *s)
{
	int n = 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_UNIFORM && !G.b[i].parent && G.b[i].used && G.b[i].whole)
			sb(s, n++ ? " %s" : "; whole numbers: %s", G.b[i].decl);
	for (int i = 0; i < G.nb; i++)
		for (int j = 0; G.b[i].str && G.b[i].used && j < G.u->structs[G.b[i].str - 1].nm; j++)
			if (G.u->structs[G.b[i].str - 1].m[j].type.base == TY_INT)
				sb(s, n++ ? " %s[].%s" : "; whole numbers: %s[].%s", G.b[i].decl, G.u->structs[G.b[i].str - 1].m[j].name);
	if (n)
		sb(s, "\n");
}

/* The uniforms and samplers in use, as they were declared, for libvcg.h's
 * params. Whole lines only. */
static void list_params(const vcg_genopts *opt)
{
	int *order = table(16);
	int no = 0;
	size_t at = 0;
	if (!opt || !opt->params || !opt->params_size)
		return;
	opt->params[0] = 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_UNIFORM && !G.b[i].parent && G.b[i].used)
			order[no++] = i;
	qsort(order, (size_t)no, sizeof(int), cmp_order);
	for (int i = 0, member = 0; i < no + G.nsmp; i++) {
		char line[200], size[12] = "", rows[12] = "", many[20] = "";
		if (i < no && G.b[order[i]].str) {
			/* float4 lights[5].color, a line for each member */
			const base *b = &G.b[order[i]];
			const vcg_struct *st = &G.u->structs[b->str - 1];
			const vcg_type *t = &st->m[member].type;
			if (t->n > 1)
				snprintf(size, sizeof(size), "%d", t->rows ? t->rows : t->n);
			if (t->rows)
				snprintf(rows, sizeof(rows), "x%d", t->n);
			if (t->arr)
				snprintf(many, sizeof(many), "[%d]", t->arr);
			snprintf(line, sizeof(line), "%s%s%s%s %s[%d].%s\n", t->base == TY_INT ? "int" : "float", size, rows, many,
			         b->decl, b->rows, st->m[member].name);
			if (++member < st->nm)
				i--;
			else
				member = 0;
		} else if (i < no) {
			const base *b = &G.b[order[i]];
			int mrows = b->isarr ? b->mrows : b->rows;
			if (b->n > 1 || mrows)
				snprintf(size, sizeof(size), "%d", mrows ? mrows : b->n);
			if (mrows)
				snprintf(rows, sizeof(rows), "x%d", b->n);
			if (b->isarr)
				snprintf(many, sizeof(many), "[%d]", mrows ? b->rows / mrows : b->rows);
			snprintf(line, sizeof(line), "%s%s%s%s %s\n", b->whole ? "int" : "float", size, rows, many, b->decl);
		} else if (G.smp[i - no].used)
			snprintf(line, sizeof(line), "%s %s\n", G.smp[i - no].cube ? "samplerCUBE" : "sampler2D", G.smp[i - no].decl);
		else
			continue;
		size_t l = strlen(line);
		if (at + l >= opt->params_size)
			return;
		memcpy(opt->params + at, line, l + 1);
		at += l;
	}
}

static char *gen_vertex(const vcg_func *f, const char **extra, int nextra, const vcg_genopts *opt)
{
	vcg_loc floc = f->loc;
	G.is_vertex = 1;
	for (int i = 0; i < f->nparams; i++) {
		const vcg_param *p = &f->params[i];
		if (p->type.base == TY_SAMPLER2D || p->type.base == TY_SAMPLER_OTHER)
			vcg_error(p->loc, "vertex shaders can't read textures here (no sample does)");
		if (p->is_out) {
			if (p->uniform)
				vcg_error(p->loc, "an output can't be a uniform");
			outputs(p->name, p->type, p->sem, p->loc);
			set_var(p->name, zero_val(p->type, p->loc), p->loc);
			G.vars[G.nvars - 1].esc = 1;
			continue;
		}
		set_var(p->name, p->uniform ? uniform_val(p->name, p->type, i * 64, p->loc)
		                            : attribute(p->name, p->type, p->sem, i * 64, p->loc), p->loc);
	}
	int ret_out = f->ret.base != TY_VOID, first_ret = G.nvo;
	if (ret_out && f->ret.base == TY_STRUCT)
		outputs("<result>", f->ret, f->sem, floc);
	else if (ret_out) {
		char s[40];
		upper(s, sizeof(s), f->sem);
		if (sem_index(s, "POSITION") != 0)
			vcg_error(floc, "a vertex shader returns void (outputs as out parameters), a struct of outputs, or a "
			                "float4 with the POSITION semantic");
		if (f->ret.rows || f->ret.n != 4 || f->ret.base == TY_SAMPLER2D)
			vcg_error(floc, "the POSITION result must be a float4");
	}

	G.scope = 0;
	exec(f->body);
	if (ret_out)
		G.ret = fold_returns(0, f->ret, floc, f->name);
	for (int k = 0; k < G.nvo; k++) {
		vout *O = &G.vo[k];
		if (ret_out && k >= first_ret) {
			O->v = output_value(O, G.ret);
			continue;
		}
		var *x = find_var(O->var);
		unsigned full = (1u << O->tn) - 1, got = (unsigned)(x->wmask >> (O->member > 0 ? 4 * O->member : 0));
		if ((got & full) != full) {
			char nm[140];
			int l = 0;
			if (is_arr(&x->v))
				snprintf(nm, sizeof(nm), "%s[%d]", O->var, O->member);
			else
				snprintf(nm, sizeof(nm), "%s%s%s", O->var, O->member >= 0 ? "." : "",
				         O->member >= 0 ? G.u->structs[G.ag[x->v.agg - 1].sidx].m[O->member].name : "");
			while (got >> l & 1)
				l++;
			if (!(got & full))
				vcg_error(O->loc, "output %s is never written", nm);
			vcg_error(O->loc, "output %s: component .%c is never written", nm, "xyzw"[l]);
		}
		O->v = output_value(O, x->v);
	}
	if (ret_out && f->ret.base != TY_STRUCT) {
		add_output("<result>", -1, f->ret, "POSITION", floc);
		G.vo[G.nvo - 1].v = bcast(G.ret, 4, floc);
	}
	int have_pos = 0;
	for (int k = 0; k < G.nvo; k++)
		have_pos |= G.vo[k].kind == 0;
	if (!have_pos)
		vcg_error(floc, "a vertex shader must write a POSITION output");
	/* registers: position, color0, texcoords by index, psize, clip distances
	 * by index (gxptool) */
	{
		int reg = 0;
		for (int kind = 0; kind < 5; kind++)
			for (int idx = 0; idx < 10; idx++)
				for (int k = 0; k < G.nvo; k++)
					if (G.vo[k].kind == kind && (kind != 2 && kind != 4 ? idx == 0 : G.vo[k].index == idx)) {
						G.vo[k].reg = reg;
						reg += G.vo[k].n;
					}
	}
	/* the .output lines, in register order */
	sbuf decls = { 0 };
	for (int kind = 0; kind < 5; kind++)
		for (int idx = 0; idx < 10; idx++)
			for (int k = 0; k < G.nvo; k++)
				if (G.vo[k].kind == kind && (kind != 2 && kind != 4 ? idx == 0 : G.vo[k].index == idx)) {
					sb(&decls, ".output %s", G.vo[k].sname);
					if (kind == 2)
						sb(&decls, " %d", G.vo[k].n);
					sb(&decls, "\n");
				}
	G.nroots = G.nvo;
	for (int k = 0; k < G.nvo; k++)
		G.roots[k] = G.vo[k].v;

	dead_code();
	fuse_mad();
	dead_code();
	index_in_memory();
	if (G.far_mode)
		far_uniforms(floc);
	vertex_regs(floc);
	{
		int w = 0;
		for (int i = 0; i < nF; i++) {
			const irop *e = &F[i];
			int b = e->op == O_MOV ? one_base(&e->s[0], e->mask) : -1;
			int same = b >= 0 && G.b[b].kind == B_TEMP && e->dst >= 0 && G.b[b].reg == G.b[e->dst].reg;
			for (int l = 0; same && l < 4; l++)
				if (e->mask >> l & 1)
					same = e->s[0].c[l].ch == l;
			if (!same)
				F[w++] = F[i];
		}
		nF = w;
	}

	/* ---- print ---- */
	sbuf s = { 0 };
	sb(&s, "; Generated by vcg from %s. Edit the source, not this file.\n",
	   opt && opt->source_name ? opt->source_name : "a Cg source");
	whole_names(&s);
	list_params(opt);
	sb(&s, ".shader vertex\n");
	for (int i = 0; i < nextra; i++)
		sb(&s, "%s\n", extra[i]);
	if (nextra)
		sb(&s, "\n");
	int *order = table(17);
	int no = 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_INPUT && G.b[i].used)
			order[no++] = i;
	qsort(order, (size_t)no, sizeof(int), cmp_order);
	for (int i = 0; i < no; i++) {
		const base *b = &G.b[order[i]];
		sb(&s, ".attribute %s %d", b->name, b->n);
		if (b->asem)
			sb(&s, " semantic=%d", b->asem);
		if (b->asemi)
			sb(&s, " semantic_index=%d", b->asemi);
		if (strcmp(b->name, b->decl))
			sb(&s, " name=%s", b->decl);
		sb(&s, "\n");
	}
	/* uniforms: 4-word ones (vec3, vec4, matrices) first, then vec2, then
	 * scalars, each in declaration order (Sony: fxaa_v puts wvp before
	 * IN.video_size although IN comes first in its source) */
	no = 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_UNIFORM && !G.b[i].parent && G.b[i].used)
			order[no++] = i;
	qsort(order, (size_t)no, sizeof(int), cmp_uniform);
	int scalars = 0;
	for (int i = 0; i < no; i++)
		scalars += G.b[order[i]].n == 1 && !G.b[order[i]].rows;
	int after3 = 0; /* the last one ended on an odd word */
	for (int i = 0; i < 2 * no; i++) {
		char code[64];
		int pass = i / no; /* those that stay in memory last */
		if (i == no)
			memmove(order + no, order, sizeof(int) * (size_t)no);
		if (G.b[order[i]].far != pass)
			continue;
		if (G.b[order[i]].str) {
			struct_line(&s, &G.b[order[i]]);
			continue;
		}
		sb(&s, ".uniform %s %d", param_name(order[i], code, sizeof(code)), G.b[order[i]].n);
		if (G.b[order[i]].rows)
			sb(&s, " array=%d", G.b[order[i]].rows);
		/* operands name even registers only */
		if (G.b[order[i]].n == 1 && (scalars > 1 || G.b[order[i]].rows || after3))
			sb(&s, " align=2");
		after3 = G.b[order[i]].n == 3 && G.b[order[i]].rows <= 1;
		if (G.b[order[i]].far)
			sb(&s, " memory");
		if (strcmp(code, G.b[order[i]].decl))
			sb(&s, " name=%s", G.b[order[i]].decl);
		sb(&s, "\n");
	}
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_LITERAL && G.b[i].used) {
			sb(&s, ".literal %s", G.b[i].name);
			for (int k = 0; k < G.b[i].n; k++)
				sb(&s, " %.9g", G.b[i].lit[k]);
			if (G.b[i].n & 1)
				sb(&s, " 0");
			sb(&s, "\n");
		}
	if (decls.s)
		sb(&s, "%s", decls.s);

	sb(&s, "\n.primary\n\tphas imm wait_cond=7\n");
	int *nosched = vcg_alloc(sizeof(int) * (size_t)(nF + 1)), nop;
	vertex_sched(nosched, &nop);
	if (nop)
		sb(&s, "\tnop nosched\n");
	for (int i = 0; i < nF; i++) {
		char line[320];
		if (F[i].op == O_SPEC || F[i].op == O_LDR) {
			if (F[i].op == O_LDR) {
				inst_text(line, sizeof(line), &F[i]);
				/* always, as Sony: a point fills one place of a batch of four,
				 * and the load of an empty one crashed the GPU (run 70) */
				sb(&s, "\t%s skipinv\n", line);
			} else
				sb(&s, "\tspec u58_55=2 category=2 u51_0=0x80000000000\n%s", nosched[i] ? "\tnop nosched\n" : "");
			continue;
		}
		inst_text(line, sizeof(line), &F[i]);
		/* tst carries it as bit 54, as in fragment programs */
		sb(&s, "\t%s skipinv%s\n", line, !nosched[i] ? "" : F[i].op == O_TST ? " u54=1" : " nosched");
	}
	/* Sony: every vertex program ends with this word (meaning unknown) */
	sb(&s, "\tspec u58_55=6 category=2 u51_0=0x75000a0200000\n");
	return s.s;
}

/* ---- fragment code layout -------------------------------------------------- */

typedef struct {
	char text[300];
	int skipinv, can_nosched, tst, writes_i;
	int can_sync, sync; /* syncstart: the next instruction waits for the pixel's neighbors */
} pline;

static void flush_segment(sbuf *s, const char *leader, pline *L, int n)
{
	if (leader)
		sb(s, "\t%s\n", leader);
	/* nosched on an instruction keeps the thread from being descheduled
	 * after the instruction that follows it (Sony's code only makes sense
	 * that way), and internal registers don't survive a deschedule
	 * (hardware run 6: test 12 showed values from other pixels). spec has the
	 * flag in our form of it, as Sony's before a write to i0-i3. phas can't
	 * carry it, so when the first instruction leaves a value
	 * in i0-i3 for the next one, a nop nosched goes in front of it, as Sony's
	 * compiler does (vita2d texture_tint_f, SDL texture_f, FXAA). */
	if (n >= 2 && L[0].writes_i && !(leader && !strncmp(leader, "spec", 4)))
		sb(s, "\tnop nosched\n");
	for (int i = 0; i < n; i++) {
		/* Sony: skipinv on every instruction, nosched on all but the last
		 * two of a run, which protects every gap between instructions from
		 * the second one on (see the nop above). tst carries it as bit 54
		 * (Sony's FXAA and xBR set u54 exactly where internal registers are
		 * live). Texture reads, kill and the phase end carry none. */
		const char *ns = "";
		if (i < n - 2 && L[i].can_nosched)
			ns = L[i].tst ? " u54=1" : " nosched";
		sb(s, "\t%s%s%s%s\n", L[i].text, L[i].skipinv ? " skipinv" : "", ns, L[i].sync ? " syncstart" : "");
	}
}

/* When a jump can take a pixel elsewhere than its three neighbors, what
 * compares them has to wait for all four: syncstart on the instruction before
 * it, and bit 1 of program_flags (.pixel_jumps). Sony's compiler has both.
 * With one but not the other the GPU crashed (hardware runs 102, 103), with
 * neither the pixels are wrong (101, 104). This is an instruction that does
 * nothing, for when the one before can't carry the flag. */
static void sync_carrier(pline *l, const irop *e)
{
	char r[90] = "r0";
	int b = e->s[0].c[0].base;
	if (b >= 0 && (G.b[b].kind == B_INPUT || in_r(b)))
		reg_off(r, sizeof(r), b, 0);
	memset(l, 0, sizeof(*l));
	snprintf(l->text, sizeof(l->text), "mov.f32 %s.x, %s.xxxx", r, r);
	l->can_nosched = 1;
}

static void print_code(sbuf *s, const val *out, int direct, int out_written)
{
	pline *L = vcg_alloc(sizeof(pline) * (size_t)(2 * nF + 8));
	int n = 0;
	const char *leader = G.has_kill ? "phas imm wait_cond=1" : "phas imm wait_cond=7";
	/* skipinv leaves out the pixels around a triangle's edge that are only
	 * there to compare with. Texture reads (for the mip level) and dsx and
	 * dsy do compare, so what comes before the last of them runs there too,
	 * as in Sony's shaders. */
	int compared = -1;
	for (int i = 0; i < nF; i++)
		if (F[i].op == O_SMP || F[i].op == O_DSX || F[i].op == O_DSY)
			compared = i;
	sb(s, "\n.primary\n");
	sbuf *whole = s, block = { 0 };
	int guard = 0;
	for (int i = 0; i < nF; i++) {
		const irop *e = &F[i];
		if (G.apart && (e->op == O_SMP || e->op == O_DSX || e->op == O_DSY)) {
			if (!n || !L[n - 1].can_sync)
				sync_carrier(&L[n++], e);
			L[n - 1].sync = 1;
		}
		if (e->op == O_BR || e->op == O_LAB) {
			flush_segment(s, leader, L, n);
			n = 0;
			leader = NULL;
			if (e->op == O_BR) {
				guard = e->pred;
				s = &block;
				s->len = 0;
				continue;
			}
			/* the block's length is known now */
			int count = 1;
			for (size_t k = 0; k < block.len; k++)
				count += block.s[k] == '\n';
			s = whole;
			sb(s, "\t%sp%d br +%d\n", guard < 0 ? "!" : "", (guard < 0 ? -guard : guard) - 1, count);
			for (const char *q = block.s, *end; count > 1; q = end + 1, count--) {
				end = strchr(q, '\n');
				sb(s, "%.*s\n", (int)(end - q), q);
			}
			continue;
		}
		if (e->op == O_SPEC) {
			flush_segment(s, leader, L, n);
			n = 0;
			/* Sony's wait after a texture read (sharp bilinear: one smp2d.f32,
			 * drc 0) */
			leader = "spec u58_55=2 category=2 u51_0=0x80000000000";
			continue;
		}
		pline *l = &L[n++];
		memset(l, 0, sizeof(*l));
		inst_text(l->text, sizeof(l->text), e);
		l->skipinv = i > compared && e->op != O_SMP && e->op != O_KILL;
		l->can_nosched = e->op != O_SMP && e->op != O_LDR && e->op != O_KILL;
		l->tst = e->op == O_TST || e->op == O_KTST;
		l->writes_i = e->dst >= 0 && G.b[e->dst].kind == B_TEMP;
		/* the instructions Sony's compiler puts it on */
		static const char *const carry[] = { "mad2.f32 ", "mul.f32 ", "add.f32 ", "min.f32 ", "max.f32 ", "frc.f32 ", "dsx.f32 ", "dsy.f32 " };
		for (size_t k = 0; k < sizeof(carry) / sizeof(carry[0]); k++)
			l->can_sync |= !strncmp(l->text, carry[k], strlen(carry[k]));
	}
	if (G.has_kill) {
		pline *l = &L[n++];
		memset(l, 0, sizeof(*l));
		snprintf(l->text, sizeof(l->text), "nop u51_44=0x40"); /* Sony: ends phase 1 */
		flush_segment(s, leader, L, n);
		/* phase 2: the color, from a register that kept it across the phase
		 * change (no internal register does) */
		char src[160];
		pack_src(src, sizeof(src), out, 0xf);
		l = &L[0];
		memset(l, 0, sizeof(*l));
		snprintf(l->text, sizeof(l->text), "pack.f16.f32 out.xyzw, %s", src);
		l->skipinv = 1;
		flush_segment(s, "phas imm wait_cond=7", L, 1);
		return;
	}
	free(block.s);
	if (!direct && !out_written) {
		pline *l = &L[n++];
		char src[160];
		memset(l, 0, sizeof(*l));
		pack_src(src, sizeof(src), out, 0xf);
		snprintf(l->text, sizeof(l->text), "pack.f16.f32 out.xyzw, %s", src);
		l->skipinv = l->can_nosched = 1;
	}
	flush_segment(s, leader, L, n);
}

/* Two single constants share a pair of registers: .xxxx and .yyyy. */
static void pair_constants(val *out)
{
	int *to = table(33), first = -1, any = 0;
	for (int b = 0; b < G.nb; b++) {
		base *l = &G.b[b];
		to[b] = -1;
		if (l->kind != B_LITERAL || !l->used || l->once || l->named || l->n != 1)
			continue;
		if (first < 0) {
			first = b;
			continue;
		}
		G.b[first].lit[1] = l->lit[0];
		G.b[first].n = 2;
		l->used = 0;
		to[b] = first;
		first = -1;
		any = 1;
	}
	for (int i = 0; i <= nF && any; i++)
		for (int k = 0; k < (i < nF ? 3 : 1); k++) {
			val *v = i < nF ? &F[i].s[k] : out;
			for (int j = 0; j < 4; j++)
				if (j < v->n && v->ty != TY_BOOL && v->c[j].base >= 0 && to[v->c[j].base] >= 0) {
					v->c[j].base = to[v->c[j].base];
					v->c[j].ch = 1;
				}
		}
}

/* ---- half precision ----------------------------------------------------------
 * A shader that only adds texture colors and multiplies them by constants, a
 * blur, runs at half precision as with Sony's compiler: texels take 2
 * registers, not 4, and one instruction works on all four channels. */

/* all four lanes of one base in order, or the base-less constant k: -2 */
static int whole(const val *v, float *k)
{
	int b = one_base(v, 0xf);
	*k = v->c[0].k;
	for (int l = 0; l < 4; l++)
		if (v->n < 4 || (b >= 0 ? v->c[l].ch != l : v->c[l].base >= 0 || v->c[l].k != *k))
			return -1;
	return b >= 0 ? b : -2;
}

/* k as a 16-bit float, rounded; for 0.001 to 1000 and their negatives */
static unsigned to_half(float k)
{
	int e;
	float m = frexpf(fabsf(k), &e); /* 0.5 to 1 times 2^e */
	unsigned h = (unsigned)(e + 14) * 1024 + (unsigned)floorf((m * 2 - 1) * 1024 + 0.5f);
	return k < 0 ? h | 0x8000 : h;
}

static int half_operand(char *o, size_t ol, const val *v, const int *reg, int konst, sbuf *lits, int *nl)
{
	float k;
	int b = whole(v, &k);
	if (b >= 0 && !konst && G.b[b].kind == B_TEXEL)
		snprintf(o, ol, "%s.xyzw", G.b[b].name);
	else if (b >= 0 && !konst && G.b[b].kind == B_TEMP && reg[b] >= 0)
		snprintf(o, ol, "r%d.xyzw", reg[b]);
	else if (b == -2 && konst && fabsf(k) < 1000.0f && fabsf(k) > 0.001f) {
		unsigned h = to_half(k);
		sb(lits, ".literal _h%d 0x%04x%04x 0\n", *nl, h, h);
		snprintf(o, ol, "_h%d.xxxx", (*nl)++);
	} else
		return 0;
	return 1;
}

/* the code, with the constants in lits, or NULL when the shader is not one */
static char *half_code(const val *out, sbuf *lits)
{
	float k;
	int end = whole(out, &k), n = 0, nl = 0;
	if (G.has_kill || G.tight || G.far_mode || end < 0 || G.b[end].kind != B_TEMP)
		return NULL;
	for (int i = 0; i < G.nb; i++)
		if ((G.b[i].kind == B_INPUT || G.b[i].kind == B_UNIFORM || G.b[i].once) && G.b[i].used)
			return NULL;
	int *reg = table(32), *last = table(33), busy[16] = { 0 };
	for (int i = 0; i < G.nb; i++)
		reg[i] = last[i] = -1;
	for (int i = 0; i < G.nops; i++) {
		const irop *o = &G.ops[i];
		if (!o->live)
			continue;
		if ((o->op != O_ADD && o->op != O_MUL && o->op != O_MAD) || o->mask != 0xf || o->neg || o->neg2 || o->abs[0] ||
		    o->abs[1] || o->abs[2] || n++ == 24)
			return NULL;
		for (int s = 0; s < 3; s++)
			if (o->s[s].n && o->s[s].c[0].base >= 0)
				last[o->s[s].c[0].base] = i;
	}
	sbuf s = { 0 };
	sb(&s, "\n.primary\n\tphas imm wait_cond=7\n");
	for (int i = 0; i < G.nops; i++) {
		const irop *o = &G.ops[i];
		if (!o->live)
			continue;
		char a[80], b[80], c[80], d[16];
		int swap = o->op != O_ADD && whole(&o->s[0], &k) == -2;
		if (!half_operand(a, sizeof(a), &o->s[swap], reg, 0, lits, &nl) ||
		    !half_operand(b, sizeof(b), &o->s[1 - swap], reg, o->op != O_ADD, lits, &nl) ||
		    (o->op == O_MAD && !half_operand(c, sizeof(c), &o->s[2], reg, 0, lits, &nl)))
			goto no;
		for (int r = 0; r < 16; r++)
			busy[r] = busy[r] && last[busy[r] - 1] > i ? busy[r] : 0;
		if (o->dst == end)
			snprintf(d, sizeof(d), "out");
		else {
			int r = 0;
			while (r < 16 && busy[r])
				r++;
			if (r == 16)
				goto no;
			busy[r] = o->dst + 1;
			reg[o->dst] = 2 * r;
			snprintf(d, sizeof(d), "r%d", 2 * r);
		}
		if (o->op == O_MAD)
			sb(&s, "\tmad2.f16 %s.xz, %s, %s, %s skipinv\n", d, a, b, c);
		else
			sb(&s, "\t%s.f16 %s.xyzw, %s, %s skipinv\n", op_names[o->op], d, a, b);
	}
	if (n)
		return s.s;
no:
	free(s.s);
	free(lits->s);
	lits->s = NULL;
	lits->len = lits->cap = 0;
	return NULL;
}

/* the once-per-draw program's text, or NULL */
static char *print_once(void)
{
	sbuf s = { 0 };
	int n = 0;
	for (int i = 0; i < G.nops; i++)
		n += G.ops[i].live && G.b[G.ops[i].dst].once;
	if (!n)
		return NULL;
	room_for_code();
	nF = 0;
	for (int i = 0; i < G.nops; i++)
		if (G.ops[i].live && G.b[G.ops[i].dst].once) {
			legal_top(&G.ops[i], i);
			G.ops[i].live = 0;
		}
	if (alloc_try(NULL, 0, table(19)) >= 0)
		vcg_error(F[0].loc, "internal error: no registers for the once-per-draw program");
	pline *L = vcg_alloc(sizeof(pline) * (size_t)(nF + 1));
	memset(L, 0, sizeof(pline) * (size_t)(nF + 1));
	for (int i = 0; i < nF; i++) {
		inst_text(L[i].text, sizeof(L[i].text), &F[i]);
		L[i].skipinv = L[i].can_nosched = 1;
		L[i].writes_i = F[i].dst >= 0 && G.b[F[i].dst].kind == B_TEMP;
	}
	snprintf(L[nF].text, sizeof(L[nF].text), "nop u51_44=0x40"); /* Sony: ends it */
	sb(&s, "\n.secondary\n");
	flush_segment(&s, NULL, L, nF + 1);
	char *text = vcg_alloc(s.len + 1);
	memcpy(text, s.s, s.len);
	free(s.s);
	return text;
}

static char *generate(const vcg_unit *u, const vcg_tokens *t, const vcg_genopts *opt, int others, int more, int tight)
{
	g_state = vcg_alloc(sizeof(state));
	G.maxb = more ? MOREB : SOMEB;
	G.maxops = more ? MOREOPS : SOMEOPS;
	G.maxc = more ? MOREC : SOMEC;
	G.b = vcg_alloc(sizeof(base) * (size_t)G.maxb);
	G.ops = vcg_alloc(sizeof(irop) * (size_t)G.maxops);
	G.cn = vcg_alloc(sizeof(cond) * (size_t)G.maxc);
	G.tight = tight;
	G.full = more > 1;
	F = NULL;
	nF = 0;
	pred_forget();
	pnext = 0;
	out_candidate = -1;
	G.u = u;
	G.far_mode = others >= 0;
	G.others = others;
	G.ncn = 2; /* C_FALSE and C_TRUE */
	G.cn[C_FALSE].kind = G.cn[C_TRUE].kind = C_CONST;
	G.cn[C_TRUE].k = 1;
	G.path = G.alive = G.callpath = C_TRUE;
	G.callalive = C_TRUE;
	G.killc = C_FALSE;
	const vcg_func *f = pick_entry(u, opt ? opt->entry : NULL,
	                               t && t->count ? t->toks[t->count - 1].loc : (vcg_loc){ "?", 0 });
	G.entry = G.fn = f;
	vcg_loc floc = f->loc;
	int is_vertex = 0;
	const char *extra[64];
	int nextra = 0;

	for (int i = 0; t && i < t->npragmas; i++) {
		const char *p = t->pragmas[i];
		if (!strncmp(p, "gxs ", 4)) {
			if (nextra < 64)
				extra[nextra++] = p + 4;
		} else if (!strcmp(p, "vertex"))
			is_vertex = 1;
		else if (!strcmp(p, "fragment"))
			is_vertex = 0;
		else
			vcg_warn(t->pragma_locs[i], "unknown #pragma %s ignored", p);
	}
	for (int i = 0; opt && i < opt->nextra && nextra < 64; i++)
		extra[nextra++] = opt->extra[i];
	/* a POSITION output makes it a vertex shader without the pragma */
	if (!is_vertex) {
		char s[40];
		upper(s, sizeof(s), f->sem);
		is_vertex = sem_index(s, "POSITION") == 0;
		for (int j = 0; f->ret.base == TY_STRUCT && j < u->structs[f->ret.sidx].nm; j++) {
			upper(s, sizeof(s), u->structs[f->ret.sidx].m[j].sem);
			is_vertex |= sem_index(s, "POSITION") == 0;
		}
		for (int i = 0; i < f->nparams && !is_vertex; i++) {
			const vcg_param *p = &f->params[i];
			upper(s, sizeof(s), p->sem);
			if (p->is_out && sem_index(s, "POSITION") == 0)
				is_vertex = 1;
			if (p->is_out && p->type.base == TY_STRUCT) {
				const vcg_struct *st = &u->structs[p->type.sidx];
				for (int j = 0; j < st->nm; j++) {
					upper(s, sizeof(s), st->m[j].sem);
					is_vertex |= sem_index(s, "POSITION") == 0;
				}
			}
		}
		for (int i = 0; i < u->nglobals; i++) {
			upper(s, sizeof(s), u->globals[i].sem);
			is_vertex |= u->globals[i].vary == 2 && sem_index(s, "POSITION") == 0;
		}
		for (int i = 0; t && i < t->npragmas; i++)
			if (!strcmp(t->pragmas[i], "fragment"))
				is_vertex = 0;
	}
	if (opt && opt->stage)
		is_vertex = opt->stage == 1;
	G.is_vertex = is_vertex;
	bind_globals(u);
	if (is_vertex)
		return gen_vertex(f, extra, nextra, opt);

	/* parameters */
	for (int i = 0; i < f->nparams; i++) {
		const vcg_param *p = &f->params[i];
		if (p->is_out) {
			set_var(p->name, zero_val(p->type, p->loc), p->loc);
			G.vars[G.nvars - 1].esc = 1;
			continue;
		}
		if (p->type.base == TY_SAMPLER2D) {
			set_var(p->name, sampler_val(p->name, p->type, i, p->loc), p->loc);
			continue;
		}
		if (p->type.base == TY_SAMPLER_OTHER)
			vcg_error(p->loc, "only sampler2D is supported");
		set_var(p->name, p->uniform ? uniform_val(p->name, p->type, p->type.base == TY_STRUCT ? i * 64 : i, p->loc)
		                            : varying(p->name, p->type, p->sem, i * 64, 0, p->loc), p->loc);
	}
	/* the color: the result, an out parameter, or a struct with it */
	const char *cname = NULL;
	int cmember = -1;
	vcg_type cty = f->ret;
	for (int i = -1; i < f->nparams + u->nglobals; i++) {
		/* the result, then parameters, then globals */
		const vcg_global *g = i >= f->nparams ? &u->globals[i - f->nparams] : NULL;
		vcg_type ty = i < 0 ? f->ret : g ? g->type : f->params[i].type;
		const char *sem = i < 0 ? f->sem : g ? g->sem : f->params[i].sem;
		if (i < 0 ? ty.base == TY_VOID : g ? g->vary != 2 : !f->params[i].is_out)
			continue;
		int nm = ty.base == TY_STRUCT ? u->structs[ty.sidx].nm : 1;
		for (int j = 0; j < nm; j++) {
			char s[40];
			if (ty.base == TY_STRUCT)
				member_sem(&u->structs[ty.sidx], j, sem, s, sizeof(s));
			else
				snprintf(s, sizeof(s), "%s", sem);
			upper(s, sizeof(s), s);
			if (s[0] && sem_index(s, "COLOR") != 0)
				vcg_error(i < 0 ? floc : g ? g->loc : f->params[i].loc,
				          "a fragment shader's result must have the COLOR semantic (no depth and no second color)");
			if (cname)
				vcg_error(floc, "a fragment shader has one color");
			cname = i < 0 ? "" : g ? g->name : f->params[i].name;
			cmember = ty.base == TY_STRUCT ? j : -1;
			cty = ty.base == TY_STRUCT ? u->structs[ty.sidx].m[j].type : ty;
		}
	}
	if (!cname || cty.arr || cty.rows || cty.base == TY_SAMPLER2D || cty.base == TY_STRUCT || cty.base == TY_VOID)
		vcg_error(floc, "the entry function must return a color (float4 : COLOR)");

	G.scope = 0;
	exec(f->body);
	if (cname[0])
		G.ret = find_var(cname)->v;
	else
		G.ret = fold_returns(0, f->ret, floc, f->name);
	if (cmember >= 0) {
		if (!is_struct(&G.ret))
			vcg_error(floc, "%s must return struct %s", f->name, u->structs[f->ret.sidx].name);
		G.ret = G.ag[G.ret.agg - 1].m[cmember];
	}
	/* fewer than four components: the rest is 0, and 1 for alpha */
	G.ret = bcast(to_float(G.ret, floc), cty.n, floc);
	val out = vconst(0, 4);
	out.c[3].k = 1;
	for (int i = 0; i < cty.n; i++)
		out.c[i] = G.ret.c[i];
	G.has_kill = G.killc != C_FALSE;

	G.roots[0] = out;
	G.nroots = 1;
	dead_code();
	once_per_draw();
	trim_lanes();
	dead_code();
	fold_ops();
	dead_code();
	fold_floors();
	fold_signs();
	dead_code();
	fold_dots();
	dead_code();
	fold_alpha();
	out = G.roots[0];
	share_base();

	/* return tex2D(...) of the first fetch, nothing else: fetch as f16
	 * straight into the output register (Sony: vita2d texture_f) */
	int direct = 0;
	if (!G.has_kill) {
		int b = one_base(&out, 0xf);
		int any_iter = 0, first_texel = -1;
		for (int i = 0; i < G.nb; i++) {
			if (G.b[i].kind == B_INPUT && G.b[i].used)
				any_iter = 1;
			if (G.b[i].kind == B_TEXEL && G.b[i].used && first_texel < 0)
				first_texel = i;
		}
		int live_ops = 0;
		for (int i = 0; i < G.nops; i++)
			live_ops += G.ops[i].live;
		if (b >= 0 && b == first_texel && !any_iter && !live_ops) {
			int ident = 1;
			for (int i = 0; i < 4; i++)
				ident &= out.c[i].ch == i;
			if (ident) {
				direct = 1;
				G.b[b].f16 = 1;
			}
		}
	}

	/* or all of it at half precision */
	sbuf half_lits = { 0 };
	char *half = direct ? NULL : half_code(&out, &half_lits);
	if (half) {
		direct = 1;
		for (int i = 0; i < G.nb; i++)
			G.b[i].f16 |= G.b[i].kind == B_TEXEL;
		for (int i = 0; i < G.nops; i++)
			G.ops[i].live = 0;
	}

	index_in_memory();
	if (G.far_mode) {
		far_uniforms(floc);
		out = G.roots[0];
	}

	if (G.tight) {
		answer_once(floc);
		order_by_need();
	}

	char *once = print_once();
	for (int i = 0; i < G.nb; i++)
		G.b[i].named = once && G.b[i].kind == B_LITERAL;
	if (!G.tight && !G.has_kill) {
		pair_up();
		gather();
		out = G.roots[0];
		if (!G.far_mode)
			find_jumps();
	}

	/* the op that may write the f16 output directly */
	if (!direct && !G.has_kill) {
		int b = one_base(&out, 0xf), last = -1;
		for (int i = 0; i < G.nops; i++)
			if (G.ops[i].live)
				last = i;
		int op = last >= 0 ? G.ops[last].op : -1;
		if (b >= 0 && G.b[b].kind == B_TEMP && last >= 0 && G.ops[last].dst == b && G.ops[last].mask == 0xf && !G.ops[last].jump &&
		    (op == O_MAD || (!G.ops[last].neg && (op == O_MUL || op == O_ADD || op == O_MIN || op == O_MAX))) && uses_of(b) == 4) {
			int ident = 1;
			for (int i = 0; i < 4; i++)
				ident &= out.c[i].ch == i;
			if (ident)
				out_candidate = last;
		}
	}

	/* Legalise and allocate; when more values are live than i0-i2 hold, or
	 * a value lives across a texture read, move the longest-lived temporary
	 * that is in the way to r registers and start again. */
	int *spilled = table(18);
	int nb0 = G.nb, ncn0 = G.ncn, out_written = 0;
	base *bsave = vcg_alloc(sizeof(base) * (size_t)nb0);
	room_for_code();
	memcpy(bsave, G.b, sizeof(base) * (size_t)nb0);
	CLEAR(spilled);
	/* a coordinate worked out for one texture read goes straight to the r
	 * registers it is read from */
	for (int i = 0; i < G.nops; i++) {
		const val *c = &G.ops[i].s[0];
		int b = c->n == 2 && G.ops[i].live && G.ops[i].op == O_SMP ? one_base(c, 3) : -1;
		if (b >= 0 && G.b[b].kind == B_TEMP && c->c[0].ch == 0 && c->c[1].ch == 1 && G.b[b].n == 2 && uses_of(b) == 2)
			spilled[b] = 1;
		/* and so does what dsx and dsy read */
		b = c->n && G.ops[i].live && (G.ops[i].op == O_DSX || G.ops[i].op == O_DSY) ? c->c[0].base : -1;
		if (b >= 0 && G.b[b].kind == B_TEMP && G.b[b].n == 1)
			spilled[b] = 1;
	}
	val out0 = out, outsrc = out;
	int *kept = table(35), first_r = 0, shortest = 0;
	for (int attempt = 0;; attempt++) {
		G.nb = nb0;
		memcpy(G.b, bsave, sizeof(base) * (size_t)nb0);
		for (int i = 0; i < nb0; i++)
			if (spilled[i])
				G.b[i].kind = B_SPILL;
		G.ncn = ncn0;
		G.kmask = 0;
		nF = 0;
		pred_forget();
		pnext = 0;
		out = out0;
		int in = 0, before[2] = { -1, -1 };
		for (int i = 0; i < G.nops; i++)
			if (G.ops[i].live) {
				if (G.ops[i].jump != in) {
					if (in)
						emit_jump(0, before, G.ops[i].loc);
					if ((in = G.ops[i].jump) != 0)
						emit_jump(in, before, G.ops[i].loc);
				}
				op_uniforms(i);
				legal_top(&G.ops[i], i);
			}
		if (in)
			emit_jump(0, before, floc);
		val_uniforms(&out, G.killc, floc);
		out_written = nF && F[nF - 1].dst == -1;
		if (G.has_kill) {
			/* phase 1 ends with the discard; the color is written in phase
			 * 2 from PA, as Sony does (ClassiCube textured_alpha_none_f) */
			int b = one_base(&out, 0xf);
			if (all_const(&out))
				literalize(&out, 0xf, floc);
			else if (!(b >= 0 && (G.b[b].kind == B_INPUT || G.b[b].kind == B_TEXEL || G.b[b].kind == B_LITERAL))) {
				int t = materialize(out, 0xf, floc).c[0].base;
				int o = new_base(B_PAKEEP, 4, "_keep", floc);
				emit_store(t, o, 0xf, floc);
				out = vbase(o);
			}
			/* the discard condition into p0, then Sony's u8 test into p1
			 * (see inst_text, O_KSOP) and !p1 kill. When every pixel goes,
			 * the or that lets some stay is left out: a kill without a guard
			 * drew black (hardware run 62) */
			int always = G.killc == C_TRUE;
			if (!always)
				(void)emit_cond_p(G.killc, 0, floc);
			int rx = new_base(B_SPILL, 2, NULL, floc);
			irop *a = emit_op(O_KSOP, rx, 1, floc);
			a->mask = 2;
			if (!always) {
				irop *b2 = emit_op(O_KOR, rx, 1, floc);
				b2->pred = -1; /* !p0 */
			}
			irop *t = emit_op(O_KTST, -3, 1, floc);
			t->s[0] = vbase(rx);
			t->pdst = 1;
			G.kmask = 1;
			irop *k = emit_op(O_KILL, -3, 0, floc);
			k->pred = -2; /* !p1 kill: hardware run 1, test 16 */
		} else if (!direct && !out_written) {
			int b = one_base(&out, 0xf);
			if (b < 0 || G.b[b].kind == B_LITERAL) {
				if (all_const(&out))
					literalize(&out, 0xf, floc);
				else
					out = materialize(out, 0xf, floc);
			}
		}
		assign_r(&out);
		int *lane = table(19);
		int bad = alloc_try(&out, 0, lane), packed = 0;
		/* single values sharing the lanes of one register (as the vertex
		 * pack's xbr fast test does on hardware) before r registers */
		if (bad >= 0 && (packed = alloc_try(&out, 1, lane) < 0) != 0)
			lane_rewrite(lane);
		if (bad < 0 || packed) {
			/* a first instruction that writes an internal register costs a nop
			 * (see flush_segment). Sony's compiler puts that value elsewhere:
			 * so do we if it doesn't take more moves then. */
			int b = nF ? F[0].dst : -1;
			if (first_r == 0 && b >= 0 && b < nb0 && G.b[b].kind == B_TEMP && G.b[b].n <= 2) {
				first_r = 1;
				shortest = nF + 1;
				memcpy(kept, spilled, sizeof(int) * (size_t)nb0);
				spilled[b] = 1;
				continue;
			}
			if (first_r != 1 || nF + (b >= 0 && G.b[b].kind == B_TEMP) < shortest)
				break;
			first_r = 2;
			memcpy(spilled, kept, sizeof(int) * (size_t)nb0);
			continue;
		}
		bad = alloc_try(&out, 0, lane);
		/* the victim: a temporary from the evaluated program (not one the
		 * legaliser made) that is live across instruction bad */
		int victim = pick_victim(nb0, bad, &out);
		if (first_r == 1 && (victim < 0 || attempt > 200)) {
			first_r = 2;
			memcpy(spilled, kept, sizeof(int) * (size_t)nb0);
			continue;
		}
		if (victim < 0 || attempt > 200) {
			if (getenv("VCG_DEBUG"))
				for (int j = 0; j < nF; j++)
					fprintf(stderr, "F%d %s dst %d mask %x s0b %d s1b %d s2b %d\n", j, op_names[F[j].op], F[j].dst,
					        F[j].mask, F[j].s[0].c[0].base, F[j].s[1].c[0].base, F[j].s[2].c[0].base);
			NO_REGS(F[bad].loc, "more values live at once than the internal registers i0-i2 hold, and none "
			                      "can be moved to r registers here");
		}
		spill(victim, spilled, nb0, &out, attempt);
	}
	outsrc = out;
	(void)outsrc;
	/* drop moves that copy a register onto itself (a dying temp's lanes
	 * landing in the same internal register) */
	{
		int w = 0;
		for (int i = 0; i < nF; i++) {
			const irop *e = &F[i];
			int b = e->op == O_MOV ? one_base(&e->s[0], e->mask) : -1;
			int same = b >= 0 && G.b[b].kind == B_TEMP && e->dst >= 0 && G.b[e->dst].kind == B_TEMP &&
			           G.b[b].reg == G.b[e->dst].reg;
			for (int l = 0; same && l < 4; l++)
				if (e->mask >> l & 1)
					same = e->s[0].c[l].ch == l;
			if (!same)
				F[w++] = F[i];
		}
		nF = w;
	}

	pair_constants(&out);

	/* ---- print ---- */
	sbuf s = { 0 };
	sb(&s, "; Generated by vcg from %s. Edit the source, not this file.\n",
	   opt && opt->source_name ? opt->source_name : "a Cg source");
	whole_names(&s);
	list_params(opt);
	sb(&s, ".shader fragment\n");
	/* Programs with several samplers were 1.4 before the block that describes
	 * them in 1.5 was understood, and stay so: the Vita takes both. A cube map
	 * needs the block. */
	int nused = 0, version = 0;
	for (int i = 0; i < G.nsmp; i++)
		nused += G.smp[i].used ? 1 + 100 * G.smp[i].cube : 0;
	for (int i = 0; i < nextra; i++)
		version |= !strncmp(extra[i], ".gxp ", 5);
	if (nused > 1 && nused < 100 && !version)
		sb(&s, ".gxp 1.4\n");
	for (int i = 0; i < nextra; i++)
		sb(&s, "%s\n", extra[i]);
	if (nextra)
		sb(&s, "\n");

	int *order = table(20);
	int no = 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_UNIFORM && !G.b[i].parent && G.b[i].used)
			order[no++] = i;
	qsort(order, (size_t)no, sizeof(int), cmp_order);
	int scalars = 0;
	for (int i = 0; i < no; i++)
		scalars += G.b[order[i]].n == 1 && !G.b[order[i]].rows;
	int after3 = 0; /* the last one ended on an odd word */
	for (int i = 0; i < 2 * no; i++) {
		char code[64];
		int pass = i / no; /* those that stay in memory last */
		if (i == no)
			memmove(order + no, order, sizeof(int) * (size_t)no);
		if (G.b[order[i]].far != pass)
			continue;
		if (G.b[order[i]].str) {
			struct_line(&s, &G.b[order[i]]);
			continue;
		}
		sb(&s, ".uniform %s %d", param_name(order[i], code, sizeof(code)), G.b[order[i]].n);
		if (G.b[order[i]].rows)
			sb(&s, " array=%d", G.b[order[i]].rows);
		/* operands name even registers only */
		if (G.b[order[i]].n == 1 && (scalars > 1 || G.b[order[i]].rows || after3))
			sb(&s, " align=2");
		after3 = G.b[order[i]].n == 3 && G.b[order[i]].rows <= 1;
		if (G.b[order[i]].far)
			sb(&s, " memory");
		if (strcmp(code, G.b[order[i]].decl))
			sb(&s, " name=%s", G.b[order[i]].decl);
		sb(&s, "\n");
	}
	int sorder[16], ns = 0;
	for (int i = 0; i < G.nsmp; i++)
		if (G.smp[i].used)
			sorder[ns++] = i;
	for (int i = 0; i < ns; i++)
		for (int j = i + 1; j < ns; j++)
			if (G.smp[sorder[j]].order < G.smp[sorder[i]].order ||
			    (G.smp[sorder[j]].order == G.smp[sorder[i]].order && sorder[j] < sorder[i])) {
				int x = sorder[i];
				sorder[i] = sorder[j];
				sorder[j] = x;
			}
	for (int i = 0; i < ns; i++)
	{
		const sampler *q = &G.smp[sorder[i]];
		sb(&s, ".sampler %s%s%s", q->name, q->dep ? " dependent" : "", q->cube ? " cube" : "");
		sb(&s, strcmp(q->name, q->decl) ? " name=%s\n" : "\n", q->decl);
	}
	/* Every Sony shader that discards (the five ClassiCube alpha-test
	 * shaders) starts its constant block with 0x0000e000, then 0 and 1 for
	 * the u8 test; no shader without a kill has the word. vcg's kill shaders
	 * without it lost pixels in hardware runs 18 to 20, with three
	 * different kill sequences. */
	if (G.kmask) {
		sb(&s, ".kill_control\n");
		sb(&s, ".literal _kmask 0x0000e000 0x00000000 0x00000001 0\n");
	}
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_LITERAL && G.b[i].used && G.b[i].once)
			sb(&s, ".scratch %s %d\n", G.b[i].name, (G.b[i].n + 1) & ~1);
		else if (G.b[i].kind == B_LITERAL && G.b[i].used) {
			/* padded to an even word count: vector operands name even
			 * registers only, so every literal must start on one */
			sb(&s, ".literal %s", G.b[i].name);
			for (int k = 0; k < G.b[i].n; k++)
				sb(&s, " %.9g", G.b[i].lit[k]);
			if (G.b[i].n & 1)
				sb(&s, " 0");
			sb(&s, "\n");
		}

	/* inputs: iterated values in parameter order, each carrying the next
	 * fetch (Sony: SDL texture_f iterates color0 and fetches texcoord0 on one
	 * descriptor); fetches left over get descriptors of their own */
	no = 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_INPUT && G.b[i].used)
			order[no++] = i;
	qsort(order, (size_t)no, sizeof(int), cmp_order);
	int *texels = table(21);
	int nt = 0, ti = 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_TEXEL && G.b[i].used)
			texels[nt++] = i;
	for (int i = 0; i < no || ti < nt; i++) {
		sb(&s, ".input");
		if (i < no) {
			const base *b = &G.b[order[i]];
			sb(&s, " iterate=%s comps=%d name=%s", b->sem, b->n <= 2 ? 2 : 4, b->name);
		}
		if (ti < nt) {
			const base *x = &G.b[texels[ti++]];
			sb(&s, " fetch=%s sampler=%s format=%s texel=%s", G.b[x->coord].sem, G.smp[x->sampler].name,
			   x->f16 ? "f16" : "f32", x->name);
		}
		sb(&s, "\n");
	}
	if (G.apart)
		sb(&s, ".pixel_jumps\n");
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_PAKEEP)
			sb(&s, ".pa_scratch %s %d\n", G.b[i].name, G.b[i].n <= 2 ? 2 : 4);

	for (const char *p = once, *e; p && *p; p = e + 1) {
		e = strchr(p, '\n');
		sb(&s, "%.*s\n", (int)(e - p), p);
	}
	if (half)
		sb(&s, "%s", half_lits.s ? half_lits.s : "");
	for (const char *p = half, *e; p && *p; p = e + 1) {
		e = strchr(p, '\n');
		sb(&s, "%.*s\n", (int)(e - p), p);
	}
	if (!half)
		print_code(&s, &out, direct, out_written);
	free(half);
	free(half_lits.s);
	return s.s;
}

typedef struct {
	const vcg_unit *u;
	const vcg_tokens *t;
	const vcg_genopts *opt;
	int more, tight;
	char *s;
} attempt;

static void try_generate(void *ctx)
{
	attempt *a = ctx;
	void *mark = vcg_mark();
	g_pixel_jumps = 0;
	g_no_once = 0;
	char *s = generate(a->u, a->t, a->opt, -1, a->more, a->tight);
	int once = 0;
	for (int i = 0; i < G.nb; i++)
		once |= G.b[i].once;
	if (once && near_words() + other_words() > SA_WORDS) {
		free(s);
		vcg_release(mark);
		vcg_warn_mute(1);
		g_no_once = 1;
		s = generate(a->u, a->t, a->opt, -1, a->more, a->tight);
	}
	if (near_words() + other_words() > SA_WORDS) {
		/* too much for the registers: again, with some of it left in memory */
		int others = other_words();
		free(s);
		vcg_release(mark);
		vcg_warn_mute(1);
		s = generate(a->u, a->t, a->opt, others, a->more, a->tight);
	}
	a->s = s;
}

/* The instructions of the primary program. saved: three times what its jumps
 * leave out for a pixel, when one in three jumps. With a jump over each side
 * of an if every pixel takes one of the two. */
static int code_size(const char *s, int *saved)
{
	int n = 0, skip[2] = { 0, 0 }; /* by the predicate's value, for the if so far */
	char pred = 0;
	*saved = 0;
	for (s = strstr(s, "\n.primary"); s && *s; s = strchr(s + 1, '\n')) {
		const char *br = s[1] == '\t' ? strstr(s, " br +") : NULL, *end = strchr(s + 1, '\n');
		n += s[1] == '\t';
		if (!br || !end || br > end)
			continue;
		int side = s[2] == '!', k = atoi(br + 5) - 1;
		if (br[-1] != pred || skip[side]) {
			*saved += 2 * (skip[0] < skip[1] ? skip[0] : skip[1]) + (skip[0] > skip[1] ? skip[0] : skip[1]);
			skip[0] = skip[1] = 0;
		}
		pred = br[-1];
		skip[side] = k;
	}
	*saved += 2 * (skip[0] < skip[1] ? skip[0] : skip[1]) + (skip[0] > skip[1] ? skip[0] : skip[1]);
	return n;
}

/* Jumps that only some pixels take need a mode of the GPU in which the whole
 * program takes about a fifth longer (hardware run 104: 15% to 35%), besides
 * the instructions they add. What they leave out must be worth that when one
 * pixel in three jumps. */
static int worth_it(const char *with, const char *without)
{
	int saved, saved0, n = code_size(with, &saved), n0 = code_size(without, &saved0);
	return 5 * (saved - saved0) >= 15 * (n - n0) + 3 * n0;
}

static char *best_generate(const vcg_unit *u, const vcg_tokens *t, const vcg_genopts *opt);

static void plain_generate(void *ctx)
{
	attempt *a = ctx;
	a->s = best_generate(a->u, a->t, a->opt);
}

char *vcg_generate(const vcg_unit *u, const vcg_tokens *t, const vcg_genopts *opt)
{
	g_no_pixel_jumps = 0;
	char *s = best_generate(u, t, opt);
	if (!g_pixel_jumps)
		return s;
	vcg_warn_mute(1); /* they were given */
	g_no_pixel_jumps = 1;
	attempt a = { u, t, opt, 0, 0, NULL };
	int failed = vcg_try(plain_generate, &a);
	vcg_warn_mute(0);
	if (failed || worth_it(s, a.s)) {
		if (!failed)
			free(a.s);
		return s;
	}
	free(s);
	return a.s;
}

static char *best_generate(const vcg_unit *u, const vcg_tokens *t, const vcg_genopts *opt)
{
	attempt a = { u, t, opt, 0, 0, NULL };
	g_no_jumps = 0;
	for (;;) {
		g_why = WHY_ANY;
		if (!vcg_try(try_generate, &a))
			break;
		/* the warnings were given by the first attempt */
		vcg_warn_mute(1);
		if (g_why == WHY_SIZE && a.more < 2)
			a.more++;
		else if (g_why == WHY_REGS && !a.tight && a.more < 2 && !g_no_jumps)
			g_no_jumps = 1;
		else if (g_why == WHY_REGS && !a.tight && a.more < 2)
			/* not for the very largest: it never helped one, and trying took
			 * most of the 17 s the Vita spent on a shader that doesn't fit */
			a.tight = 1;
		else if (g_why == WHY_ORDER && a.tight == 1)
			a.tight = 2;
		else
			vcg_error_again();
	}
	vcg_warn_mute(0);
	return a.s;
}
