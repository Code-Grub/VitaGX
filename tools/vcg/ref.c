/*
 * ref.c - run a vcg shader's Cg source directly, as the reference the
 * compiled program is checked against (milestone 2).
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * This walks the parsed source with plain float maths, one fragment at a
 * time, on the same seeded inputs gxptool's host evaluator gives the
 * compiled .gxp (tools/gxptool/eval.h): varyings by semantic, uniforms by
 * name, textures by sampler name through the same host sampler. It shares
 * nothing with gen.c's code generation, so a mistake there (a wrong
 * swizzle, operand, sign or register) shows up as a different result.
 *
 * Structs, matrices and arrays are trees of values here (rval.sub), copied
 * whole; whole numbers are worked out with integer maths.
 *
 * It reads the language vcg compiles: +, -, *, /, unary minus, swizzles,
 * constructors and casts, min, max, saturate, clamp, lerp, tex2D, mul, dot,
 * floor, frac, helper functions, static const globals, struct parameters,
 * matrix uniforms and their rows, declarations, assignments (with swizzled
 * targets and +=, -=, *=, /=) and return. Vertex shaders read attributes by
 * name and write their out parameters. half and fixed are computed as
 * float; the result is rounded to f16 by the caller when the program writes
 * f16. Division is a times 1/b, as on the GPU (rcp), so that floor() of a
 * quotient that is an exact integer doesn't land on the other side.
 */
#include "vcg.h"
#include "../gxptool/eval.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct rval rval;
struct rval {
	int n; /* 0 for a sampler, or when nsub is set */
	float v[4];
	const char *sampler;
	int whole;      /* an int */
	int nsub, sidx; /* a struct (sidx its type + 1), matrix or array: its parts */
	int arr;        /* parts are an array's */
	rval *sub;
};

typedef struct {
	char name[64];
	rval v;
} rvar;

static struct {
	const vcg_unit *u;
	uint32_t seed;
	rvar vars[256];
	int nvars;
	int returned, depth;
	int killed;    /* discard ran */
	int brk, cont; /* break or continue in the loop body being run */
	rval ret;
	int scope, nglob; /* the running function's first variable; static globals */
} S;

/* What ddx and ddy were asked about at the two neighbors, by the call and how
 * many times it had run. */
#define MAXSLOPE 256
typedef struct {
	const vcg_node *call;
	int times, n;
	float v[4];
} slope;
static slope g_slope[3][MAXSLOPE];
static int g_nslope[3], g_pixel, g_unclear;

/* parts of values, given back when the next run starts */
#define POOL 40000
static rval g_pool[POOL];
static int g_npool;

static rval *parts(int n, vcg_loc loc)
{
	if (g_npool + n > POOL)
		vcg_error(loc, "the reference ran out of room for structs and arrays");
	g_npool += n;
	return memset(&g_pool[g_npool - n], 0, sizeof(rval) * (size_t)n);
}

static rval copy(rval v, vcg_loc loc)
{
	if (v.nsub) {
		rval *s = parts(v.nsub, loc);
		for (int i = 0; i < v.nsub; i++)
			s[i] = copy(v.sub[i], loc);
		v.sub = s;
	}
	return v;
}

static int is_matrix(const rval *v) { return v->nsub && !v->sidx && !v->arr; }

static rval rnum(float k, int n)
{
	rval r;
	memset(&r, 0, sizeof(r));
	r.n = n;
	for (int i = 0; i < n; i++)
		r.v[i] = k;
	return r;
}

static rval rcast(rval v, int n, vcg_loc loc)
{
	if (v.nsub)
		vcg_error(loc, "a struct, matrix or array where a vector is needed");
	if (!v.n)
		vcg_error(loc, "a sampler can only be passed to tex2D");
	if (v.n == n)
		return v;
	if (v.n == 1) {
		for (int i = 1; i < n; i++)
			v.v[i] = v.v[0];
		v.n = n;
		return v;
	}
	if (v.n > n) {
		v.n = n;
		return v;
	}
	vcg_error(loc, "can't use a %d-component value where %d are needed", v.n, n);
}

static int nparts(vcg_type ty)
{
	return ty.arr ? ty.arr : ty.base == TY_STRUCT ? S.u->structs[ty.sidx].nm : ty.rows;
}

static vcg_type part_type(vcg_type ty, int i)
{
	if (ty.arr)
		ty.arr = 0;
	else if (ty.base == TY_STRUCT)
		return S.u->structs[ty.sidx].m[i].type;
	else
		ty.rows = 0;
	return ty;
}

static rval shell(vcg_type ty, vcg_loc loc)
{
	rval r;
	memset(&r, 0, sizeof(r));
	r.nsub = nparts(ty);
	r.arr = ty.arr != 0;
	r.sidx = !ty.arr && ty.base == TY_STRUCT ? ty.sidx + 1 : 0;
	r.sub = parts(r.nsub, loc);
	return r;
}

/* v converted to type ty (scalars fill structs and matrices) */
static rval as_type(rval v, vcg_type ty, vcg_loc loc)
{
	int k = nparts(ty);
	if (k) {
		rval r = shell(ty, loc);
		if (v.nsub ? v.nsub < k || v.sidx != r.sidx || v.arr != r.arr : v.n != 1)
			vcg_error(loc, "a value of another type");
		for (int i = 0; i < k; i++)
			r.sub[i] = as_type(v.nsub ? v.sub[i] : v, part_type(ty, i), loc);
		return r;
	}
	if (ty.base == TY_SAMPLER2D) {
		if (!v.sampler)
			vcg_error(loc, "a sampler is needed here");
		return v;
	}
	v = rcast(v, ty.n, loc);
	v.whole = ty.base == TY_INT;
	for (int i = 0; i < v.n; i++)
		if (ty.base == TY_INT)
			v.v[i] = truncf(v.v[i]);
		else if (ty.base == TY_BOOL)
			v.v[i] = v.v[i] != 0;
	return v;
}

static rval zero(vcg_type ty, vcg_loc loc)
{
	rval r;
	memset(&r, 0, sizeof(r));
	return ty.base == TY_SAMPLER2D ? r : as_type(rnum(0, 1), ty, loc);
}

static rvar *rfind(const char *name)
{
	for (int i = S.nvars - 1; i >= S.scope; i--)
		if (!strcmp(S.vars[i].name, name))
			return &S.vars[i];
	for (int i = (S.scope < S.nglob ? S.scope : S.nglob) - 1; i >= 0; i--)
		if (!strcmp(S.vars[i].name, name))
			return &S.vars[i];
	return NULL;
}

static rvar *rglobal(const char *name)
{
	for (int i = 0; i < S.nglob; i++)
		if (!strcmp(S.vars[i].name, name))
			return &S.vars[i];
	return NULL;
}

static void rset(const char *name, rval v, vcg_loc loc)
{
	if (S.nvars == 256)
		vcg_error(loc, "too many variables");
	snprintf(S.vars[S.nvars].name, sizeof(S.vars[S.nvars].name), "%s", name);
	S.vars[S.nvars++].v = copy(v, loc);
}

/* uniform NAME, whose first vec4 row (of an array or matrix) is number at */
static rval uniform(const char *name, vcg_type ty, int at, vcg_loc loc)
{
	int k = nparts(ty);
	if (k) {
		rval r = shell(ty, loc);
		for (int i = 0; i < k; i++) {
			char nm[140];
			vcg_type p = part_type(ty, i);
			if (r.arr && p.base == TY_STRUCT) {
				snprintf(nm, sizeof(nm), "%s[%d]", name, i);
				r.sub[i] = uniform(nm, p, 0, loc);
			} else if (r.sidx) {
				snprintf(nm, sizeof(nm), "%s.%s", name, S.u->structs[ty.sidx].m[i].name);
				r.sub[i] = uniform(nm, p, 0, loc);
			} else
				r.sub[i] = uniform(name, p, at + i * (p.rows ? p.rows : 1), loc);
		}
		return r;
	}
	rval r = rnum(0, ty.n);
	r.whole = ty.base == TY_INT;
	for (int i = 0; i < ty.n; i++)
		r.v[i] = ev_in_uniform(S.seed, name, 4 * at + i);
	return r;
}

static rval reval(const vcg_node *n);
static void rexec(const vcg_node *n);

static rval rinit(const vcg_node *n, vcg_type ty);

/* a sampler, or an array of them named tex, tex[1], tex[2] ... */
static rval rsampler(const char *name, vcg_type ty, vcg_loc loc)
{
	rval r;
	if (!ty.arr) {
		memset(&r, 0, sizeof(r));
		r.sampler = name;
		return r;
	}
	static char names[8][80];
	r = shell(ty, loc);
	for (int i = 0; i < ty.arr && i < 8; i++) {
		snprintf(names[i], sizeof(names[i]), "%.60s[%d]", name, i);
		r.sub[i].sampler = names[i];
	}
	return r;
}

static rval rlookup(const char *name, vcg_loc loc)
{
	rvar *x = rfind(name);
	if (x)
		return x->v;
	for (int i = 0; i < S.u->nglobals; i++) {
		const vcg_global *g = &S.u->globals[i];
		if (strcmp(g->name, name))
			continue;
		if (g->type.base == TY_SAMPLER2D)
			return rsampler(g->name, g->type, loc);
		if (g->is_const)
			return rinit(g->init, g->type);
		return uniform(g->name, g->type, 0, loc);
	}
	vcg_error(loc, "unknown name %s", name);
}

static int rswz(char c)
{
	const char *p = strchr("xyzw", c);
	if (p && c)
		return (int)(p - "xyzw");
	p = strchr("rgba", c);
	return p && c ? (int)(p - "rgba") : -1;
}

static rval rbin(char op, rval a, rval b, vcg_loc loc)
{
	if (is_matrix(&a) || is_matrix(&b)) { /* element by element */
		rval r = is_matrix(&a) ? a : b;
		int k = r.nsub;
		r.sub = parts(k, loc);
		for (int i = 0; i < k; i++)
			r.sub[i] = rbin(op, is_matrix(&a) ? a.sub[i] : a, is_matrix(&b) ? b.sub[i] : b, loc);
		return r;
	}
	int whole = a.whole && b.whole;
	if (!whole && strchr("%ASR", op)) /* A is &, S << and R >> */
		vcg_error(loc, "%% & << and >> are for whole numbers");
	int n = a.n > b.n ? a.n : b.n;
	if (!a.n || !b.n)
		vcg_error(loc, "a sampler can only be passed to tex2D");
	if (a.n != b.n && a.n != 1 && b.n != 1)
		vcg_error(loc, "mixing %d- and %d-component values", a.n, b.n);
	a = rcast(a, n, loc);
	b = rcast(b, n, loc);
	for (int i = 0; i < n; i++)
		switch (op) {
		case '+': a.v[i] = a.v[i] + b.v[i]; break;
		case '-': a.v[i] = a.v[i] - b.v[i]; break;
		case '*': a.v[i] = a.v[i] * b.v[i]; break;
		case '/':
			if (whole)
				a.v[i] = (float)((long long)a.v[i] / (long long)b.v[i]);
			else
				a.v[i] = a.v[i] * (1.0f / b.v[i]);
			break;
		case '%': a.v[i] = (float)((long long)a.v[i] % (long long)b.v[i]); break;
		case 'A': a.v[i] = (float)((long long)a.v[i] & (long long)b.v[i]); break;
		case 'S': a.v[i] = (float)((long long)a.v[i] * (1LL << (int)b.v[i])); break;
		case 'R': a.v[i] = (float)((long long)a.v[i] >> (int)b.v[i]); break;
		case '<': a.v[i] = fminf(a.v[i], b.v[i]); break; /* min */
		case '>': a.v[i] = fmaxf(a.v[i], b.v[i]); break; /* max */
		/* comparisons and logic: 1.0 true, 0.0 false */
		case 'l': a.v[i] = a.v[i] < b.v[i]; break;
		case 'L': a.v[i] = a.v[i] <= b.v[i]; break;
		case 'g': a.v[i] = a.v[i] > b.v[i]; break;
		case 'G': a.v[i] = a.v[i] >= b.v[i]; break;
		case 'e': a.v[i] = a.v[i] == b.v[i]; break;
		case 'n': a.v[i] = a.v[i] != b.v[i]; break;
		case '&': a.v[i] = a.v[i] != 0 && b.v[i] != 0; break;
		default: a.v[i] = a.v[i] != 0 || b.v[i] != 0; break; /* '|' */
		}
	a.whole = whole;
	return a;
}

static float rdot(rval a, rval b)
{
	float r = 0;
	for (int i = 0; i < a.n; i++)
		r += a.v[i] * b.v[i];
	return r;
}

static rval rarg(const vcg_node *n, int i, int want)
{
	if (n->nlist != want)
		vcg_error(n->loc, "%s takes %d arguments", n->name, want);
	rval v = reval(n->list[i]);
	if (!v.n)
		vcg_error(n->loc, "a sampler can only be passed to tex2D");
	return v;
}

/* where an assignment or an out argument goes */
typedef struct {
	rval *v;
	int idx[4], len; /* lanes of a vector; 0: all of v */
} place;
static place rplace(const vcg_node *n);
static void rput(const place *p, rval r, vcg_loc loc);

static rval run_function(const vcg_func *fn, const vcg_node *n, const rval *given)
{
	rval args[VCG_MAXPARAMS];
	static place outs[34][VCG_MAXPARAMS];
	if (++S.depth > 32)
		vcg_error(n->loc, "functions nested too deep");
	place *o = outs[S.depth];
	for (int k = 0; k < fn->nparams; k++) {
		const vcg_param *p = &fn->params[k];
		if (p->is_out)
			o[k] = rplace(n->list[k]);
		args[k] = p->is_out && !p->is_in ? zero(p->type, p->loc) : as_type(given ? given[k] : reval(n->list[k]), p->type, n->list[k]->loc);
	}
	int save = S.nvars, scope = S.scope;
	S.scope = save;
	for (int k = 0; k < fn->nparams; k++)
		rset(fn->params[k].name, args[k], fn->params[k].loc);
	S.returned = 0;
	rexec(fn->body);
	if (!S.returned && fn->ret.base != TY_VOID)
		vcg_error(fn->loc, "%s ends without return", fn->name);
	rval res = fn->ret.base == TY_VOID ? rnum(0, 0) : S.killed ? zero(fn->ret, fn->loc) : as_type(S.ret, fn->ret, n->loc);
	if (!S.killed)
		S.returned = 0;
	S.nvars = save;
	S.scope = scope;
	for (int k = 0; k < fn->nparams; k++)
		if (fn->params[k].is_out)
			rput(&o[k], S.vars[save + k].v, n->loc);
	S.depth--;
	return res;
}

/* Does v fit a parameter of type t exactly (2), with a conversion (1) or not
 * (0)? */
static int fits(const rval *v, vcg_type t)
{
	int k = nparts(t);
	if (v->nsub || k) {
		if (v->nsub != k || v->arr != (t.arr != 0) || v->sidx != (!t.arr && t.base == TY_STRUCT ? t.sidx + 1 : 0))
			return 0;
		return !(is_matrix(v) && v->sub[0].n != t.n) * 2;
	}
	if (!v->n || t.base == TY_SAMPLER2D)
		return !v->n && v->sampler && t.base == TY_SAMPLER2D ? 2 : 0;
	if (v->n == t.n)
		return v->whole == (t.base == TY_INT) ? 2 : 1;
	return v->n == 1 || v->n > t.n;
}

static rval rcall(const vcg_node *n)
{
	const vcg_func *own = NULL;
	int found = 0;
	for (int i = 0; !n->is_ctor && i < S.u->nfuncs; i++)
		if (!strcmp(S.u->funcs[i].name, n->name) && S.u->funcs[i].nparams == n->nlist)
			own = &S.u->funcs[i], found++;
	if (found == 1)
		return run_function(own, n, NULL);
	if (found > 1) {
		/* several: sizes first, then kinds of number */
		rval v[VCG_MAXPARAMS];
		int best = -1;
		for (int i = 0; i < n->nlist; i++)
			v[i] = reval(n->list[i]);
		for (int i = 0; i < S.u->nfuncs; i++) {
			const vcg_func *c = &S.u->funcs[i];
			int score = 0;
			if (strcmp(c->name, n->name) || c->nparams != n->nlist)
				continue;
			for (int k = 0; k < n->nlist && score >= 0; k++) {
				int e = fits(&v[k], c->params[k].type);
				int size = v[k].nsub || !v[k].n || v[k].n == c->params[k].type.n;
				score = e ? score + e + (size ? 100 : v[k].n == 1 ? 50 : 0) : -1;
			}
			if (score > best) {
				best = score;
				own = c;
			}
		}
		if (best < 0)
			vcg_error(n->loc, "no %s fits", n->name);
		return run_function(own, n, v);
	}

	const char *f = n->name;
	if (n->is_ctor && nparts(n->type)) {
		if (n->nlist == 1)
			return as_type(reval(n->list[0]), n->type, n->loc);
		vcg_node l = *n;
		l.kind = N_LIST;
		return rinit(&l, n->type);
	}
	if (n->is_ctor && (n->type.base == TY_BOOL || n->type.base == TY_INT)) {
		vcg_node c = *n;
		c.type.base = TY_FLOAT;
		rval r = rcall(&c);
		for (int i = 0; i < r.n; i++)
			r.v[i] = n->type.base == TY_BOOL ? (float)(r.v[i] != 0) : truncf(r.v[i]);
		r.whole = n->type.base == TY_INT;
		return r;
	}
	if (n->is_ctor) {
		int want = n->type.n;
		if (n->nlist == 1) {
			rval v = reval(n->list[0]);
			v.whole = 0;
			if (v.n == 1 || v.n >= want)
				return rcast(v, want, n->loc);
		}
		rval r = rnum(0, want);
		int k = 0;
		for (int i = 0; i < n->nlist; i++) {
			rval v = reval(n->list[i]);
			for (int j = 0; j < v.n; j++) {
				if (k == want)
					vcg_error(n->loc, "too many components for %s", f);
				r.v[k++] = v.v[j];
			}
		}
		if (k != want)
			vcg_error(n->loc, "%s needs %d components", f, want);
		return r;
	}
	if (!strcmp(f, "tex2Dlod") || !strcmp(f, "tex2Dbias") || !strncmp(f, "texCUBE", 7)) {
		int cube = f[3] == 'C', mode = !f[cube ? 7 : 5] ? 0 : strstr(f, "bias") ? 1 : 2;
		if (n->nlist != 2)
			vcg_error(n->loc, "%s takes 2 arguments", f);
		rval s = reval(n->list[0]), at = reval(n->list[1]);
		if (s.n || !s.sampler || at.n < (mode ? 4 : 3))
			vcg_error(n->loc, "%s needs a sampler and a coordinate", f);
		rval r = rnum(0, 4);
		ev_in_texel(S.seed, s.sampler, cube, at.v, mode, mode ? at.v[3] : 0, r.v);
		return r;
	}
	if (!strcmp(f, "tex2D") || !strcmp(f, "tex2Dproj")) {
		if (n->nlist != 2)
			vcg_error(n->loc, "tex2D takes 2 arguments");
		rval s = reval(n->list[0]), uv = reval(n->list[1]);
		if (s.n || !s.sampler || uv.n < 2)
			vcg_error(n->loc, "tex2D needs a sampler and a coordinate");
		if (f[5]) { /* tex2Dproj */
			float w = 1.0f / uv.v[uv.n - 1];
			uv.v[0] *= w;
			uv.v[1] *= w;
		}
		rval r = rnum(0, 4);
		ev_in_sample(S.seed, s.sampler, uv.v[0], uv.v[1], r.v);
		return r;
	}
	if (!strcmp(f, "mul")) {
		if (n->nlist != 2)
			vcg_error(n->loc, "mul takes 2 arguments");
		rval a = reval(n->list[0]), b = reval(n->list[1]);
		int am = is_matrix(&a), bm = is_matrix(&b);
		/* a vector is a matrix of one row on the left, one column on the right */
		int R = am ? a.nsub : 1, K = am ? a.sub[0].n : a.n, C = bm ? b.sub[0].n : 1;
		if ((!am && a.n == 1) || (!bm && b.n == 1))
			return rbin('*', a, b, n->loc);
		if (K != (bm ? b.nsub : b.n))
			vcg_error(n->loc, "mul of sizes that don't fit");
		rval r = rnum(0, am && bm ? 0 : am ? R : C);
		if (am && bm) {
			r.nsub = R;
			r.sub = parts(R, n->loc);
		}
		for (int i = 0; i < R; i++)
			for (int j = 0; j < C; j++) {
				float x = 0;
				for (int k = 0; k < K; k++)
					x += (am ? a.sub[i].v[k] : a.v[k]) * (bm ? b.sub[k].v[j] : b.v[k]);
				if (am && bm) {
					r.sub[i].n = C;
					r.sub[i].v[j] = x;
				} else
					r.v[am ? i : j] = x;
			}
		return r;
	}
	if (!strcmp(f, "transpose")) {
		rval a = reval(n->list[0]), r;
		if (n->nlist != 1 || !is_matrix(&a))
			vcg_error(n->loc, "transpose takes a matrix");
		r = a;
		r.nsub = a.sub[0].n;
		r.sub = parts(r.nsub, n->loc);
		for (int i = 0; i < r.nsub; i++) {
			r.sub[i].n = a.nsub;
			for (int j = 0; j < a.nsub; j++)
				r.sub[i].v[j] = a.sub[j].v[i];
		}
		return r;
	}
	if (!strcmp(f, "atan2")) {
		rval a = rarg(n, 0, 2), b = rarg(n, 1, 2);
		int k = a.n > b.n ? a.n : b.n;
		a = rcast(a, k, n->loc);
		b = rcast(b, k, n->loc);
		for (int i = 0; i < k; i++)
			a.v[i] = atan2f(a.v[i], b.v[i]);
		return a;
	}
	if (!strcmp(f, "atan") || !strcmp(f, "asin") || !strcmp(f, "acos")) {
		rval a = rarg(n, 0, 1);
		for (int i = 0; i < a.n; i++) {
			float x = a.v[i];
			/* Cg leaves asin(2) open; vcg answers as for 1 */
			float in = x < -1 ? -1 : x > 1 ? 1 : x;
			a.v[i] = f[1] == 't' ? atanf(x) : f[1] == 's' ? asinf(in) : acosf(in);
		}
		return a;
	}
	if (!strcmp(f, "fmod")) {
		rval a = rarg(n, 0, 2), b = rarg(n, 1, 2);
		int k = a.n > b.n ? a.n : b.n;
		a = rcast(a, k, n->loc);
		b = rcast(b, k, n->loc);
		a.whole = 0;
		for (int i = 0; i < k; i++)
			a.v[i] -= b.v[i] * truncf(a.v[i] * (1.0f / b.v[i]));
		return a;
	}
	if (!strcmp(f, "trunc")) {
		rval a = rarg(n, 0, 1);
		for (int i = 0; i < a.n; i++)
			a.v[i] = truncf(a.v[i]);
		return a;
	}
	if (!strcmp(f, "dot")) {
		rval a = rarg(n, 0, 2), b = rarg(n, 1, 2), r = rnum(0, 1);
		int k = a.n > b.n ? a.n : b.n;
		a = rcast(a, k, n->loc);
		b = rcast(b, k, n->loc);
		for (int i = 0; i < a.n; i++)
			r.v[0] += a.v[i] * b.v[i];
		return r;
	}
	if (!strcmp(f, "ddx") || !strcmp(f, "ddy") || !strcmp(f, "fwidth")) {
		rval a = rarg(n, 0, 1), r = rnum(0, a.n);
		slope *l = g_slope[g_pixel];
		int times = 0;
		for (int i = 0; i < g_nslope[g_pixel]; i++)
			times += l[i].call == n;
		if (g_nslope[g_pixel] == MAXSLOPE)
			vcg_error(n->loc, "the reference ran out of room for derivatives");
		l = &l[g_nslope[g_pixel]++];
		l->call = n;
		l->times = times;
		memcpy(l->v, a.v, sizeof(l->v));
		for (int k = 1; k <= 2 && !g_pixel; k++) {
			const slope *q = NULL;
			if (f[0] == 'd' && k != (f[2] == 'x' ? 1 : 2))
				continue;
			for (int i = 0; i < g_nslope[k]; i++)
				if (g_slope[k][i].call == n && g_slope[k][i].times == times)
					q = &g_slope[k][i];
			g_unclear |= !q;
			for (int i = 0; q && i < a.n; i++)
				r.v[i] += f[0] == 'd' ? q->v[i] - a.v[i] : fabsf(q->v[i] - a.v[i]);
		}
		return r;
	}
	if (!strcmp(f, "floor") || !strcmp(f, "frac")) {
		rval a = rarg(n, 0, 1);
		for (int i = 0; i < a.n; i++)
			a.v[i] = f[1] == 'l' ? floorf(a.v[i]) : a.v[i] - floorf(a.v[i]);
		return a;
	}
	if (!strcmp(f, "min") || !strcmp(f, "max"))
		return rbin(f[1] == 'i' ? '<' : '>', rarg(n, 0, 2), rarg(n, 1, 2), n->loc);
	if (!strcmp(f, "saturate")) {
		rval v = rarg(n, 0, 1);
		return rbin('>', rbin('<', v, rnum(1, 1), n->loc), rnum(0, 1), n->loc);
	}
	if (!strcmp(f, "clamp")) /* max(low, min(high, x)): it decides what not-a-number becomes */
		return rbin('>', rbin('<', rarg(n, 0, 3), rarg(n, 2, 3), n->loc), rarg(n, 1, 3), n->loc);
	if (!strcmp(f, "lerp")) {
		rval a = rarg(n, 0, 3), b = rarg(n, 1, 3), t = rarg(n, 2, 3);
		return rbin('+', a, rbin('*', t, rbin('-', b, a, n->loc), n->loc), n->loc);
	}
	{
		/* one-argument maths, lane by lane */
		static const char *const un[] = { "rsqrt", "sqrt", "exp", "exp2", "log", "log2", "abs", "ceil", "sign", "rcp" };
		for (unsigned k = 0; k < sizeof(un) / sizeof(un[0]); k++)
			if (!strcmp(f, un[k])) {
				rval a = rarg(n, 0, 1);
				for (int i = 0; i < a.n; i++) {
					float x = a.v[i];
					switch (k) {
					case 0: x = 1.0f / sqrtf(x); break;
					case 1: x = sqrtf(x); break;
					case 2: x = expf(x); break;
					case 3: x = exp2f(x); break;
					case 4: x = logf(x); break;
					case 5: x = log2f(x); break;
					case 6: x = fabsf(x); break;
					case 7: x = ceilf(x); break;
					case 8: x = x > 0 ? 1.0f : x < 0 ? -1.0f : 0.0f; break;
					default: x = 1.0f / x; break;
					}
					a.v[i] = x;
				}
				return a;
			}
	}
	if (!strcmp(f, "pow")) {
		rval a = rarg(n, 0, 2), b = rarg(n, 1, 2);
		int k = a.n > b.n ? a.n : b.n;
		a = rcast(a, k, n->loc);
		b = rcast(b, k, n->loc);
		for (int i = 0; i < k; i++)
			a.v[i] = exp2f(b.v[i] * log2f(fabsf(a.v[i]))); /* as Sony's compiler: pow(0, 0) is not a number */
		return a;
	}
	if (!strcmp(f, "normalize")) {
		rval a = rarg(n, 0, 1);
		float l = 1.0f / sqrtf(rdot(a, a));
		for (int i = 0; i < a.n; i++)
			a.v[i] *= l;
		return a;
	}
	if (!strcmp(f, "length")) {
		rval a = rarg(n, 0, 1);
		return rnum(sqrtf(rdot(a, a)), 1);
	}
	if (!strcmp(f, "distance")) {
		rval d = rbin('-', rarg(n, 0, 2), rarg(n, 1, 2), n->loc);
		return rnum(sqrtf(rdot(d, d)), 1);
	}
	if (!strcmp(f, "step"))
		return rbin('G', rarg(n, 1, 2), rarg(n, 0, 2), n->loc);
	if (!strcmp(f, "smoothstep")) {
		rval a = rarg(n, 0, 3), b = rarg(n, 1, 3), x = rarg(n, 2, 3);
		int k = x.n > a.n ? x.n : a.n;
		a = rcast(a, k, n->loc);
		b = rcast(b, k, n->loc);
		x = rcast(x, k, n->loc);
		for (int i = 0; i < k; i++) {
			float t = (x.v[i] - a.v[i]) * (1.0f / (b.v[i] - a.v[i]));
			t = t < 1 ? t : 1;
			t = t > 0 ? t : 0;
			x.v[i] = t * t * (3.0f - 2.0f * t);
		}
		return x;
	}
	if (!strcmp(f, "reflect")) {
		rval i = rarg(n, 0, 2), nn = rarg(n, 1, 2);
		float d = 2.0f * rdot(nn, i);
		for (int k = 0; k < i.n; k++)
			i.v[k] -= d * nn.v[k];
		return i;
	}
	if (!strcmp(f, "cross")) {
		rval a = rarg(n, 0, 2), b = rarg(n, 1, 2), r = rnum(0, 3);
		r.v[0] = a.v[1] * b.v[2] - a.v[2] * b.v[1];
		r.v[1] = a.v[2] * b.v[0] - a.v[0] * b.v[2];
		r.v[2] = a.v[0] * b.v[1] - a.v[1] * b.v[0];
		return r;
	}
	if (!strcmp(f, "any") || !strcmp(f, "all")) {
		rval a = rarg(n, 0, 1);
		int r = f[1] == 'l';
		for (int i = 0; i < a.n; i++)
			r = f[1] == 'l' ? r && a.v[i] != 0 : r || a.v[i] != 0;
		return rnum((float)r, 1);
	}
	if (!strcmp(f, "sin") || !strcmp(f, "cos") || !strcmp(f, "tan")) {
		rval a = rarg(n, 0, 1);
		for (int i = 0; i < a.n; i++)
			a.v[i] = f[0] == 's' ? sinf(a.v[i]) : f[0] == 'c' ? cosf(a.v[i]) : tanf(a.v[i]);
		return a;
	}
	vcg_error(n->loc, "the reference does not know %s", f);
}

static int member(const rval *v, const char *name, vcg_loc loc)
{
	const vcg_struct *st = &S.u->structs[v->sidx - 1];
	for (int i = 0; i < st->nm; i++)
		if (!strcmp(st->m[i].name, name))
			return i;
	vcg_error(loc, "no member %s", name);
}

static int flat(const vcg_node *n, float *o, int k, int max)
{
	if (n->kind == N_LIST) {
		for (int i = 0; i < n->nlist; i++)
			k = flat(n->list[i], o, k, max);
		return k;
	}
	rval v = reval(n);
	for (int i = 0; i < v.n; i++, k++)
		if (k < max)
			o[k] = v.v[i];
	return k;
}

/* { ... } or an expression as the first value of a type */
static rval rinit(const vcg_node *n, vcg_type ty)
{
	if (n->kind != N_LIST)
		return as_type(reval(n), ty, n->loc);
	int k = nparts(ty);
	if (k && n->nlist == k) {
		rval r = shell(ty, n->loc);
		for (int i = 0; i < k; i++)
			r.sub[i] = rinit(n->list[i], part_type(ty, i));
		return r;
	}
	float f[256 * 4];
	int want = (k ? k : 1) * ty.n;
	if (want > 1024 || flat(n, f, 0, want) != want)
		vcg_error(n->loc, "the list has the wrong length");
	if (!k) {
		rval r = rnum(0, ty.n);
		memcpy(r.v, f, sizeof(float) * (size_t)ty.n);
		return as_type(r, ty, n->loc);
	}
	rval r = shell(ty, n->loc);
	for (int i = 0; i < k; i++) {
		r.sub[i] = rnum(0, ty.n);
		memcpy(r.sub[i].v, f + i * ty.n, sizeof(float) * (size_t)ty.n);
		r.sub[i] = as_type(r.sub[i], part_type(ty, i), n->loc);
	}
	return r;
}

static rval reval(const vcg_node *n)
{
	switch (n->kind) {
	case N_NUM:
	{
		rval r = rnum((float)n->num, 1);
		r.whole = n->is_int;
		return r;
	}
	case N_IDENT:
		return rlookup(n->name, n->loc);
	case N_INDEX: {
		/* an array of structs can be large: only the element asked for */
		for (int g = 0; n->a->kind == N_IDENT && !rfind(n->a->name) && g < S.u->nglobals; g++) {
			const vcg_global *u = &S.u->globals[g];
			if (!u->uniform || !u->type.arr || u->type.base != TY_STRUCT || strcmp(u->name, n->a->name))
				continue;
			char nm[140];
			int i = (int)reval(n->b).v[0];
			snprintf(nm, sizeof(nm), "%s[%d]", u->name, i < 0 ? 0 : i >= u->type.arr ? u->type.arr - 1 : i);
			return uniform(nm, part_type(u->type, 0), 0, n->loc);
		}
		rval a = reval(n->a), k = reval(n->b);
		int m = a.nsub ? a.nsub : a.n, i = (int)k.v[0];
		i = i < 0 ? 0 : i >= m ? m - 1 : i; /* what vcg does past the ends */
		if (a.nsub)
			return a.sub[i];
		return rnum(a.v[i], 1);
	}
	case N_SWZ: {
		rval a = reval(n->a), r = rnum(0, 0);
		if (a.sidx)
			return a.sub[member(&a, n->name, n->loc)];
		if (is_matrix(&a)) {
			for (const char *p = n->name; *p == '_' && r.n < 4; p += p[1] == 'm' ? 4 : 3) {
				int m = p[1] == 'm';
				r.v[r.n++] = a.sub[p[1 + m] - (m ? '0' : '1')].v[p[2 + m] - (m ? '0' : '1')];
			}
			return r;
		}
		int len = (int)strlen(n->name);
		if (!a.n || len < 1 || len > 4)
			vcg_error(n->loc, "bad swizzle");
		for (int i = 0; i < len; i++) {
			int k = rswz(n->name[i]);
			if (k < 0 || k >= a.n)
				vcg_error(n->loc, "bad swizzle .%s", n->name);
			r.v[i] = a.v[k];
		}
		r.n = len;
		return r;
	}
	case N_UNARY: {
		rval a = reval(n->a);
		if (n->op[0] == '-' && is_matrix(&a))
			return rbin('*', a, rnum(-1, 1), n->loc);
		if (n->op[0] == '-')
			for (int i = 0; i < a.n; i++)
				a.v[i] = -a.v[i];
		else if (n->op[0] == '!')
			for (int i = 0; i < a.n; i++)
				a.v[i] = a.v[i] == 0;
		else if (n->op[0] != '+')
			vcg_error(n->loc, "the reference does not know '%s'", n->op);
		return a;
	}
	case N_BIN: {
		static const struct { const char *op; char c; } ops[] = {
			{ "+", '+' }, { "-", '-' }, { "*", '*' }, { "/", '/' }, { "<", 'l' }, { "<=", 'L' }, { ">", 'g' },
			{ ">=", 'G' }, { "==", 'e' }, { "!=", 'n' }, { "&&", '&' }, { "||", '|' }, { "%", '%' },
			{ "&", 'A' }, { "<<", 'S' }, { ">>", 'R' },
		};
		for (unsigned k = 0; k < sizeof(ops) / sizeof(ops[0]); k++)
			if (!strcmp(n->op, ops[k].op))
				return rbin(ops[k].c, reval(n->a), reval(n->b), n->loc);
		vcg_error(n->loc, "the reference does not know '%s'", n->op);
	}
	case N_COND: {
		rval c = reval(n->a), a = reval(n->b), b = reval(n->c);
		if (a.nsub || b.nsub)
			return c.v[0] != 0 ? a : b;
		int k = a.n > b.n ? a.n : b.n;
		if (c.n > k)
			k = c.n;
		c = rcast(c, k, n->loc);
		a = rcast(a, k, n->loc);
		b = rcast(b, k, n->loc);
		for (int i = 0; i < k; i++)
			a.v[i] = c.v[i] != 0 ? a.v[i] : b.v[i];
		return a;
	}
	case N_CALL:
		return rcall(n);
	default:
		vcg_error(n->loc, "the reference does not run this expression");
	}
}

static place rplace(const vcg_node *n)
{
	place p;
	memset(&p, 0, sizeof(p));
	if (n->kind == N_IDENT) {
		rvar *x = rfind(n->name);
		if (!x)
			vcg_error(n->loc, "can only assign to a local variable");
		p.v = &x->v;
		return p;
	}
	if (n->kind != N_SWZ && n->kind != N_INDEX)
		vcg_error(n->loc, "can only assign to a variable or a part of one");
	p = rplace(n->a);
	int idx[4], len = 0;
	if (n->kind == N_INDEX) {
		int i = (int)reval(n->b).v[0], m = p.v->nsub ? p.v->nsub : p.v->n;
		i = i < 0 ? 0 : i >= m ? m - 1 : i;
		if (p.v->nsub) {
			p.v = &p.v->sub[i];
			return p;
		}
		idx[len++] = i;
	} else if (p.v->sidx) {
		p.v = &p.v->sub[member(p.v, n->name, n->loc)];
		return p;
	} else
		for (const char *s = n->name; *s && len < 4; s++)
			idx[len++] = rswz(*s);
	for (int i = 0; i < len; i++) {
		if (idx[i] < 0 || idx[i] >= (p.len ? p.len : p.v->n))
			vcg_error(n->loc, "bad write mask");
		if (p.len)
			idx[i] = p.idx[idx[i]];
	}
	memcpy(p.idx, idx, sizeof(idx));
	p.len = len;
	return p;
}

static rval rget(const place *p)
{
	rval r = *p->v;
	if (p->len) {
		r.n = p->len;
		for (int i = 0; i < p->len; i++)
			r.v[i] = p->v->v[p->idx[i]];
	}
	return r;
}

static void rput(const place *p, rval r, vcg_loc loc)
{
	rval *v = p->v;
	if (v->nsub) {
		if (!r.nsub && r.n == 1) {
			for (int i = 0; i < v->nsub; i++) {
				place q = { &v->sub[i], { 0 }, 0 };
				rput(&q, r, loc);
			}
			return;
		}
		if (r.nsub != v->nsub || r.sidx != v->sidx || r.arr != v->arr)
			vcg_error(loc, "a value of another type");
		r = copy(r, loc);
		memcpy(v->sub, r.sub, sizeof(rval) * (size_t)v->nsub);
		return;
	}
	int len = p->len ? p->len : v->n;
	r = rcast(r, len, loc);
	for (int i = 0; i < len; i++)
		v->v[p->len ? p->idx[i] : i] = v->whole ? truncf(r.v[i]) : r.v[i];
}

static void rassign(const vcg_node *n)
{
	place p = rplace(n->a);
	rval cur = rget(&p), r = reval(n->b);
	if (n->op[0] != '=')
		r = rbin(n->op[0], cur, r, n->loc);
	rput(&p, r, n->loc);
}

static void rloop(const vcg_node *n)
{
	int save = S.nvars;
	const vcg_node *cond = n->kind == N_FOR ? n->b : n->a, *body = n->kind == N_FOR ? n->d : n->b;
	if (n->kind == N_FOR && n->a)
		rexec(n->a);
	for (int it = 0;; it++) {
		if (it == 4096)
			vcg_error(n->loc, "the reference ran this loop 4096 times");
		if (cond && (n->kind != N_DO || it > 0) && reval(cond).v[0] == 0)
			break;
		S.brk = S.cont = 0;
		rexec(body);
		int b = S.brk;
		S.brk = S.cont = 0;
		if (b || S.returned)
			break;
		if (n->kind == N_FOR && n->c)
			rexec(n->c);
	}
	S.nvars = save;
}

static void rexec(const vcg_node *n)
{
	if (S.returned || S.brk || S.cont)
		return;
	switch (n->kind) {
	case N_BLOCK: {
		int save = S.nvars;
		for (int i = 0; i < n->nlist && !S.returned && !S.brk && !S.cont; i++)
			rexec(n->list[i]);
		S.nvars = save;
		return;
	}
	case N_DECL:
		for (const vcg_node *d = n; d; d = d->next) {
			rval v;
			v = d->a ? rinit(d->a, d->type) : zero(d->type, d->loc);
			rset(d->name, v, d->loc);
		}
		return;
	case N_IF:
		if (reval(n->a).v[0] != 0)
			rexec(n->b);
		else if (n->c)
			rexec(n->c);
		return;
	case N_FOR:
	case N_WHILE:
	case N_DO:
		rloop(n);
		return;
	case N_BREAK:
		S.brk = 1;
		return;
	case N_CONTINUE:
		S.cont = 1;
		return;
	case N_DISCARD:
		S.killed = 1;
		S.returned = 1;
		return;
	case N_ASSIGN:
		rassign(n);
		return;
	case N_RETURN:
		if (n->a)
			S.ret = reval(n->a);
		S.returned = 1;
		return;
	case N_EXPR:
		(void)reval(n->a);
		return;
	default:
		vcg_error(n->loc, "the reference does not run this statement");
	}
}

static const char *sem_name(const char *sem, char *buf, size_t n)
{
	char s[32];
	size_t i;
	for (i = 0; sem[i] && i + 1 < sizeof(s); i++)
		s[i] = (char)(sem[i] >= 'a' && sem[i] <= 'z' ? sem[i] - 32 : sem[i]);
	s[i] = 0;
	if (!strcmp(s, "COLOR") || !strcmp(s, "COLOR0"))
		snprintf(buf, n, "color0");
	else if (!strcmp(s, "WPOS"))
		snprintf(buf, n, "wpos");
	else if (!strncmp(s, "TEXCOORD", 8) && s[8] >= '0' && s[8] <= '9' && !s[9])
		snprintf(buf, n, "texcoord%c", s[8]);
	else
		return NULL;
	return buf;
}

static void upper(char *o, size_t ol, const char *s)
{
	size_t i;
	for (i = 0; s[i] && i + 1 < ol; i++)
		o[i] = (char)(s[i] >= 'a' && s[i] <= 'z' ? s[i] - 32 : s[i]);
	o[i] = 0;
}

/* a vertex output semantic as the evaluator names it: position, color0,
 * texcoordN, psize, clipN */
static const char *out_name(const char *sem, char *buf, size_t n)
{
	char s[32];
	upper(s, sizeof(s), sem);
	if (!strcmp(s, "POSITION") || !strcmp(s, "POSITION0"))
		snprintf(buf, n, "position");
	else if (!strcmp(s, "COLOR") || !strcmp(s, "COLOR0"))
		snprintf(buf, n, "color0");
	else if (!strcmp(s, "PSIZE") || !strcmp(s, "PSIZE0"))
		snprintf(buf, n, "psize");
	else if (!strcmp(s, "TEXCOORD"))
		snprintf(buf, n, "texcoord0");
	else if (!strncmp(s, "TEXCOORD", 8) && s[8] >= '0' && s[8] <= '9' && !s[9])
		snprintf(buf, n, "texcoord%c", s[8]);
	else if (!strcmp(s, "CLP"))
		snprintf(buf, n, "clip0");
	else if (!strncmp(s, "CLP", 3) && s[3] >= '0' && s[3] <= '7' && !s[4])
		snprintf(buf, n, "clip%c", s[3]);
	else
		return NULL;
	return buf;
}

/* member j's semantic, as gen.c's documentation has it */
static void member_semantic(const vcg_struct *st, int j, const char *sem, char *o, size_t ol)
{
	char base[32];
	upper(base, sizeof(base), sem);
	int first = !strncmp(base, "TEXCOORD", 8) ? (base[8] ? base[8] - '0' : 0) : -1;
	if (st->m[j].sem[0])
		snprintf(o, ol, "%s", st->m[j].sem);
	else if (first >= 0)
		snprintf(o, ol, "TEXCOORD%d", first + j);
	else
		snprintf(o, ol, "%s", sem);
}

static int has_position(const vcg_unit *u, vcg_type ty, const char *sem)
{
	char s[32];
	upper(s, sizeof(s), sem);
	int r = !strcmp(s, "POSITION") || !strcmp(s, "POSITION0");
	for (int j = 0; ty.base == TY_STRUCT && j < u->structs[ty.sidx].nm; j++) {
		upper(s, sizeof(s), u->structs[ty.sidx].m[j].sem);
		r |= !strcmp(s, "POSITION") || !strcmp(s, "POSITION0");
	}
	return r;
}

static int is_vertex(const vcg_unit *u, const vcg_func *f)
{
	int r = has_position(u, f->ret, f->sem);
	for (int i = 0; i < f->nparams; i++)
		r |= f->params[i].is_out && has_position(u, f->params[i].type, f->params[i].sem);
	for (int i = 0; i < u->nglobals; i++)
		r |= u->globals[i].vary == 2 && has_position(u, u->globals[i].type, u->globals[i].sem);
	return r;
}

/* an input of the entry function */
static rval input(const char *name, vcg_type ty, const char *sem, int vertex, vcg_loc loc)
{
	char nm[140], s[40];
	if (ty.base == TY_STRUCT) {
		const vcg_struct *st = &S.u->structs[ty.sidx];
		rval r = shell(ty, loc);
		for (int j = 0; j < st->nm; j++) {
			snprintf(nm, sizeof(nm), "%s.%s", name, st->m[j].name);
			member_semantic(st, j, sem, s, sizeof(s));
			r.sub[j] = input(nm, st->m[j].type, s, vertex, loc);
		}
		return r;
	}
	rval v = rnum(0, ty.n);
	if (vertex)
		for (int c = 0; c < ty.n; c++)
			v.v[c] = ev_in_attribute(S.seed, name, c);
	else if (sem_name(sem, nm, sizeof(nm)))
		for (int c = 0; c < ty.n; c++)
			v.v[c] = ev_in_varying(S.seed, nm, c);
	/* anything else is something vcg must not have read */
	return v;
}

static void add_out(ev_out *out, const char *what, rval v, vcg_loc loc)
{
	if (out->nout == EV_MAXOUT)
		vcg_error(loc, "too many outputs");
	/* sizes the hardware doesn't get are filled up: 0, and 1 for alpha */
	int n = v.n, full = !strcmp(what, "color0") ? 4 : !strncmp(what, "texcoord", 8) ? (n <= 2 ? 2 : 4) : n;
	for (int i = n; i < full; i++)
		v.v[i] = what[0] == 'c' && i == 3 ? 1.0f : 0.0f;
	snprintf(out->o[out->nout].what, sizeof(out->o[out->nout].what), "%s", what);
	out->o[out->nout].n = full;
	memcpy(out->o[out->nout].v, v.v, sizeof(v.v));
	out->nout++;
}

/* every output in an out parameter or result */
static void add_outs(ev_out *out, rval v, vcg_type ty, const char *sem, vcg_loc loc)
{
	char w[16], s[40];
	if (ty.base == TY_STRUCT) {
		const vcg_struct *st = &S.u->structs[ty.sidx];
		for (int j = 0; j < st->nm; j++) {
			member_semantic(st, j, sem, s, sizeof(s));
			add_outs(out, v.sub[j], st->m[j].type, s, loc);
		}
		return;
	}
	if (ty.arr) {
		/* one semantic each, numbered from the array's */
		size_t l = strcspn(sem, "0123456789");
		int first = atoi(sem + l);
		vcg_type el = ty;
		el.arr = 0;
		for (int j = 0; j < ty.arr; j++) {
			snprintf(s, sizeof(s), "%.*s%d", (int)l, sem, first + j);
			add_outs(out, v.sub[j], el, s, loc);
		}
		return;
	}
	if (!out_name(sem, w, sizeof(w)))
		vcg_error(loc, "the reference does not know output semantic %s", sem);
	add_out(out, w, rcast(v, ty.n, loc), loc);
}

static void run_pixel(const vcg_unit *u, const char *entry, uint32_t seed, ev_out *out)
{
	const vcg_func *f = NULL;
	for (int i = 0; i < u->nfuncs; i++)
		if (!strcmp(u->funcs[i].name, entry ? entry : "main"))
			f = &u->funcs[i];
	if (!f && !entry && u->nfuncs == 1)
		f = &u->funcs[0];
	if (!f)
		vcg_error((vcg_loc){ "?", 0 }, "no entry function");
	memset(&S, 0, sizeof(S));
	memset(out, 0, sizeof(*out));
	S.u = u;
	S.seed = seed;
	g_npool = 0;
	int vertex = is_vertex(u, f);
	for (int i = 0; i < u->nglobals; i++) {
		const vcg_global *g = &u->globals[i];
		if (!g->is_var && !g->vary)
			continue;
		rset(g->name, g->vary == 1 ? input(g->name, g->type, g->sem, vertex, g->loc) : g->init ? rinit(g->init, g->type) : zero(g->type, g->loc), g->loc);
		S.nglob = S.scope = S.nvars;
	}
	S.scope = 0;
	for (int i = 0; i < f->nparams; i++) {
		const vcg_param *p = &f->params[i];
		rval v = rnum(0, 0);
		if (p->type.base == TY_SAMPLER2D)
			v = rsampler(p->name, p->type, p->loc);
		else if (p->is_out)
			v = zero(p->type, p->loc);
		else if (p->uniform)
			v = uniform(p->name, p->type, 0, p->loc);
		else
			v = input(p->name, p->type, p->sem, vertex, p->loc);
		rset(p->name, v, p->loc);
	}
	rexec(f->body);
	if (!vertex) {
		if (S.killed) {
			out->killed = 1;
			return;
		}
		ev_out all;
		memset(&all, 0, sizeof(all));
		for (int i = 0; i < f->nparams; i++)
			if (f->params[i].is_out)
				add_outs(&all, rfind(f->params[i].name)->v, f->params[i].type, f->params[i].sem, f->loc);
		for (int i = 0; i < u->nglobals; i++)
			if (u->globals[i].vary == 2)
				add_outs(&all, rglobal(u->globals[i].name)->v, u->globals[i].type, u->globals[i].sem, f->loc);
		if (f->ret.base != TY_VOID) {
			if (!S.returned)
				vcg_error(f->loc, "%s ends without return", f->name);
			add_outs(&all, as_type(S.ret, f->ret, f->loc), f->ret, f->sem[0] || f->ret.base == TY_STRUCT ? f->sem : "COLOR",
			         f->loc);
		}
		memcpy(out->v, all.o[0].v, sizeof(out->v));
		return;
	}
	/* vertex outputs: out parameters (struct members by their semantic) and
	 * the result */
	for (int i = 0; i < f->nparams; i++)
		if (f->params[i].is_out)
			add_outs(out, rfind(f->params[i].name)->v, f->params[i].type, f->params[i].sem, f->params[i].loc);
	for (int i = 0; i < u->nglobals; i++)
		if (u->globals[i].vary == 2)
			add_outs(out, rglobal(u->globals[i].name)->v, u->globals[i].type, u->globals[i].sem, f->loc);
	if (f->ret.base != TY_VOID) {
		if (!S.returned)
			vcg_error(f->loc, "%s ends without return", f->name);
		add_outs(out, as_type(S.ret, f->ret, f->loc), f->ret, f->sem, f->loc);
	}
}

void vcg_ref_run(const vcg_unit *u, const char *entry, uint32_t seed, ev_out *out)
{
	memset(g_nslope, 0, sizeof(g_nslope));
	g_pixel = g_unclear = 0;
	run_pixel(u, entry, seed, out);
	if (!g_nslope[0])
		return;
	/* it takes derivatives: the neighbors, then this pixel again */
	for (int k = 2; k >= 0; k--) {
		g_pixel = k;
		g_nslope[k] = 0;
		g_unclear = 0;
		ev_at_pixel(k);
		run_pixel(u, entry, seed, out);
	}
	out->unclear = g_unclear;
}

typedef struct {
	const char *path, *text, *entry;
	const vcg_ppopts *pp;
	uint32_t first;
	int n;
	ev_out *out;
} job;

static void reference(void *ctx)
{
	job *j = ctx;
	vcg_tokens toks;
	vcg_lex(j->path, j->text, j->pp, &toks);
	vcg_unit *u = vcg_alloc(sizeof(*u));
	vcg_parse(&toks, u);
	for (int i = 0; i < j->n; i++)
		vcg_ref_run(u, j->entry, j->first + (uint32_t)i, &j->out[i]);
}

int vcg_reference(const char *path, const char *text, const vcg_ppopts *pp, const char *entry, uint32_t first, int n,
                  ev_out *out, char *err, size_t errlen)
{
	job j = { path, text, entry, pp, first, n, out };
	return vcg_guard(reference, &j, err, errlen);
}
