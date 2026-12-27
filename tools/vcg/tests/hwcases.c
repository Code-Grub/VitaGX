/*
 * hwcases.c - make test cases for examples/vcgports.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 *   hwcases OUT.bin SEEDS SHADER.cg...
 *
 * Compiles each shader with vcg and runs its Cg source directly (ref.c) on
 * random inputs. The file holds the compiled shaders, the inputs and the
 * answers; the app draws with the same inputs on the Vita and compares.
 * Inputs where the compiled shader and the source differ here already
 * (maths that magnifies rounding), or that read a texture close to the edge
 * of a texel, are passed over.
 */
#include "../vcg.h"
#include "../../gxptool/eval.h"
#include "../../gxptool/gxp.h"
#include "../../gxptool/shortform.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../gxptool/mem.h"

#define MAXTRY 6000

static FILE *O;
static long g_len;
static int g_edge, g_far; /* a read near a texel's edge; a texcoord past 5 */
static uint32_t g_seed;
static float g_wpos[4];
static char g_smp[8][64];
static int g_nsmp;

static void put(const void *p, size_t n) { fwrite(p, 1, n, O); g_len += (long)n; }
static void put32(uint32_t v) { put(&v, 4); }
static void putname(const char *s) { char b[48] = { 0 }; snprintf(b, sizeof(b), "%s", s); put(b, 48); }

/* The app makes the same 8x8 textures: examples/vcgports/main.c. */
static void texel(int k, int x, int y, float o[4])
{
	o[0] = (float)(x * 36) / 255.0f;
	o[1] = (float)(y * 36) / 255.0f;
	o[2] = (float)((x * y * 5 + k * 60) & 255) / 255.0f;
	o[3] = (float)(255 - (x + y) * 8) / 255.0f;
}

static void sample(void *ctx, const char *name, float u, float v, float o[4])
{
	int k = 0;
	(void)ctx;
	while (k < g_nsmp && strcmp(g_smp[k], name))
		k++;
	float x = (u - floorf(u)) * 8, y = (v - floorf(v)) * 8, fx = x - floorf(x), fy = y - floorf(y);
	if (!(fabsf(u) < 100 && fabsf(v) < 100) || fx < 0.05f || fx > 0.95f || fy < 0.05f || fy > 0.95f) {
		g_edge = 1;
		x = y = 0;
	}
	texel(k, (int)x & 7, (int)y & 7, o);
}

/* what the seeded inputs would give, except wpos: the pixel drawn */
static const ev_inputs *g_hooks;
static float varying(void *ctx, const char *what, int c)
{
	(void)ctx;
	if (!strcmp(what, "wpos"))
		return g_wpos[c];
	g_far |= !strncmp(what, "texcoord", 8) && what[8] > '5';
	ev_set_inputs(NULL);
	float r = ev_in_varying(g_seed, what, c);
	ev_set_inputs(g_hooks);
	/* the GPU clamps colors between the two shaders */
	return strcmp(what, "color0") ? r : r < 0 ? 0 : r > 1 ? 1 : r;
}

static char *load(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char *b = calloc(1, (size_t)n + 1), *d = b;
	if (fread(b, 1, (size_t)n, f) != (size_t)n)
		n = 0;
	fclose(f);
	for (char *s = b; *s; s++)
		if (*s != '\r')
			*d++ = *s;
	*d = 0;
	return b;
}

/* The GPU takes a point's size from the PSIZE output, and from whatever is
 * there if the shader has none (hardware run 52). Give it 3 pixels. */
static char *with_psize(char *gxs)
{
	char *code = strstr(gxs, "\n.primary\n"), *end = strstr(gxs, "\tspec u58_55=6");
	if (strstr(gxs, ".output psize") || !strstr(gxs, ".output position") || !code || !end)
		return gxs;
	char *r = malloc(strlen(gxs) + 200);
	sprintf(r, "%.*s.literal _psize 3 0\n.output psize\n%.*s\tmov.f32 psize.x, _psize.xxxx skipinv\n%s", (int)(code - gxs), gxs,
	        (int)(end - code), code, end);
	free(gxs);
	return r;
}

static int shader(const char *path, int seeds, int index)
{
	char err[1024], *text = load(path), *gxs;
	uint8_t *bin;
	size_t bl;
	vcg_ppopts pp;
	vcg_genopts go;
	gxp_program p;
	memset(&pp, 0, sizeof(pp));
	memset(&go, 0, sizeof(go));
	const char *base = path;
	for (const char *s = path; *s; s++)
		if (*s == '/' || *s == '\\')
			base = s + 1;
	go.source_name = base;
	if (!text || vcg_compile(path, text, &pp, &go, &gxs, err, sizeof(err)) || gxs_assemble(gxs = with_psize(gxs), &bin, &bl, err, sizeof(err)) ||
	    gxp_parse(&p, bin, bl, err, sizeof(err))) {
		fprintf(stderr, "%s: %s\n", path, text ? err : "can't read it");
		return 0;
	}
	const char *whole = strstr(gxs, "; whole numbers: ");
	ev_set_whole(whole ? whole + 17 : NULL);
	ev_prog *e = ev_load(&p, base, EV_VCG, err, sizeof(err));
	if (!e) {
		fprintf(stderr, "%s: %s\n", path, err);
		return 0;
	}
	ev_inputs hooks = { NULL, varying, NULL, sample };
	g_hooks = &hooks;
	g_nsmp = 0;
	int np = (int)p.hdr[H_PARAMETER_COUNT], nu = 0, na = 0;
	for (int i = 0; i < np; i++) {
		if (p.params[i].category == 2 && g_nsmp < 4)
			snprintf(g_smp[g_nsmp++], 64, "%s", p.params[i].name);
		else if (p.params[i].category == 1)
			nu++;
		else if (p.params[i].category == 0)
			na++;
		else {
			fprintf(stderr, "%s: too many textures, or an unknown parameter\n", path);
			return 0;
		}
	}

	/* pick the seeds */
	uint32_t pick[64];
	static ev_out want[64];
	int n = 0;
	int vertex = 0, nout = 0;
	for (uint32_t s = 1; s <= MAXTRY && n < seeds; s++) {
		static ev_out all[1];
		ev_out got;
		char why[200];
		g_seed = s;
		g_edge = g_far = 0;
		/* cell n of this shader: 4x4 pixels, the second of them read */
		g_wpos[0] = (float)((index * seeds + n) % 240 * 4) + 1.5f;
		g_wpos[1] = (float)((index * seeds + n) / 240 % 136 * 4) + 1.5f;
		g_wpos[2] = 0.5f;
		g_wpos[3] = 1.0f;
		ev_set_inputs(&hooks);
		int bad = vcg_reference(path, text, &pp, NULL, s, 1, &all[0], err, sizeof(err)) || ev_run(e, s, &got, err, sizeof(err));
		ev_set_inputs(NULL);
		if (g_far) {
			fprintf(stderr, "%s: uses more than six texture coordinates\n", path);
			return 0;
		}
		if (bad) {
			fprintf(stderr, "%s: %s\n", path, err);
			return 0;
		}
		ev_out *w = &all[0];
		/* the added size is not one of the source's outputs */
		for (int k = 0; k < got.nout; k++)
			if (!strcmp(got.o[k].what, "psize") && got.nout > w->nout)
				got.o[k] = got.o[--got.nout];
		if (g_edge || w->unclear || !ev_same(&got, w, 4e-3f, NULL, why, sizeof(why)))
			continue;
		if (w->nout) {
			/* the point must land inside the view */
			const float *q = NULL;
			for (int k = 0; k < w->nout; k++)
				if (!strcmp(w->o[k].what, "position"))
					q = w->o[k].v;
			if (!q || !(q[3] > 0.2f && q[3] < 50 && fabsf(q[0]) < 0.9f * q[3] && fabsf(q[1]) < 0.9f * q[3] &&
			            fabsf(q[2]) < 0.9f * q[3]))
				continue;
			vertex = 1;
			nout = w->nout;
		}
		int finite = 1;
		for (int c = 0; !w->nout && !w->killed && c < 4; c++)
			finite &= isfinite(w->v[c]);
		for (int k = 0; k < w->nout; k++)
			for (int c = 0; c < w->o[k].n; c++)
				finite &= isfinite(w->o[k].v[c]);
		if (!finite)
			continue;
		pick[n] = s;
		want[n++] = *w;
	}
	if (n < 4) {
		fprintf(stderr, "%s: only %d usable inputs\n", path, n);
		return 0;
	}

	putname(base);
	put32((uint32_t)vertex);
	put32((uint32_t)bl);
	put32((uint32_t)nu);
	put32((uint32_t)g_nsmp);
	put32((uint32_t)na);
	put32((uint32_t)nout);
	put32((uint32_t)n);
	put32((uint32_t)(index * seeds)); /* first cell */
	while (g_len & 15)
		put("", 1);
	put(bin, bl);
	while (g_len & 15)
		put("", 1);
	for (int cat = 1; cat >= 0; cat--) /* uniforms, then attributes */
		for (int i = 0; i < np; i++)
			if (p.params[i].category == (unsigned)cat) {
				putname(p.params[i].name);
				put32(p.params[i].component_count);
				put32(p.params[i].array_size);
			}
	for (int i = 0; i < g_nsmp; i++)
		putname(g_smp[i]);
	for (int k = 0; k < nout; k++) {
		putname(want[0].o[k].what);
		put32((uint32_t)want[0].o[k].n);
	}
	for (int j = 0; j < n; j++) {
		for (int i = 0; i < np; i++)
			if (p.params[i].category == 1)
				for (uint32_t a = 0; a < p.params[i].array_size; a++)
					for (uint32_t c = 0; c < p.params[i].component_count; c++) {
						float v = ev_in_uniform(pick[j], p.params[i].name, (int)(4 * a + c));
						put(&v, 4);
					}
		if (vertex) {
			for (int i = 0; i < np; i++)
				for (int c = 0; p.params[i].category == 0 && c < 4; c++) {
					float v = ev_in_attribute(pick[j], p.params[i].name, c);
					put(&v, 4);
				}
			for (int k = 0; k < nout; k++)
				put(want[j].o[k].v, 16);
			continue;
		}
		for (int t = 0; t < 7; t++) /* what pass_v passes on */
			for (int c = 0; c < 4; c++) {
				char nm[16];
				snprintf(nm, sizeof(nm), t < 6 ? "texcoord%d" : "color0", t);
				float v = ev_in_varying(pick[j], nm, c);
				put(&v, 4);
			}
		put(want[j].v, 16);
		put32((uint32_t)want[j].killed);
	}
	printf("%-28s %s, %d inputs, %zu bytes\n", base, vertex ? "vertex" : "fragment", n, bl);
	ev_free(e);
	gxp_free(&p);
	free(bin);
	free(gxs);
	free(text);
	return 1;
}

int main(int argc, char **argv)
{
	if (argc < 4 || atoi(argv[2]) < 1 || atoi(argv[2]) > 64 || !(O = fopen(argv[1], "wb"))) {
		fprintf(stderr, "usage: hwcases OUT.bin SEEDS(1-64) SHADER.cg...\n");
		return 2;
	}
	int n = 0;
	put32(0x48584756); /* VGXH */
	put32(0);
	for (int i = 3; i < argc; i++)
		n += shader(argv[i], atoi(argv[2]), n);
	fseek(O, 4, SEEK_SET);
	uint32_t v = (uint32_t)n;
	fwrite(&v, 4, 1, O);
	fclose(O);
	printf("%d of %d shaders, %ld bytes\n", n, argc - 3, g_len);
	return n == argc - 3 ? 0 : 1;
}
