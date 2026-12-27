/*
 * lib_test.c - vcg as a library (libvcg.c): many shaders in one process.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 *   lib_test SHADER.cg...
 *
 * Each shader is compiled three times: in order, in reverse with a broken
 * shader before each, and once more after running out of memory. Every time
 * must give the same bytes, equal to the committed SHADER.gxp if there is
 * one, and leave nothing allocated.
 */
#include "../libvcg.h"
#include "../../gxptool/mem.h"
#undef malloc
#undef calloc
#undef realloc
#undef free

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); putchar('\n'); g_fail++; } } while (0)

static long g_live, g_count, g_failAt = -1;
static size_t g_bytes, g_peak;
static unsigned g_junk;

static void *count_malloc(size_t n)
{
	if (g_failAt >= 0 && g_count++ >= g_failAt)
		return NULL;
	size_t *p = malloc(n + 16);
	if (!p)
		return NULL;
	*p = n;
	/* junk, other junk every time: the same bytes must come out */
	memset((char *)p + 16, (int)(0x5a + 37 * g_junk++) & 0xff, n);
	g_live++;
	g_bytes += n;
	if (g_bytes > g_peak)
		g_peak = g_bytes;
	return (char *)p + 16;
}

static void count_free(void *q)
{
	if (!q)
		return;
	size_t *p = (size_t *)((char *)q - 16);
	g_live--;
	g_bytes -= *p;
	free(p);
}

static char *load(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	*n = (size_t)ftell(f);
	fseek(f, 0, SEEK_SET);
	char *b = calloc(1, *n + 1);
	if (fread(b, 1, *n, f) != *n)
		*n = 0;
	fclose(f);
	return b;
}

static const char *const kBroken[] = {
	"float4 main(float4 c : COLOR) : COLOR { return c + undefined_name; }",
	"#define A(x\nfloat4 main() : COLOR { return 1; }",
	"#if 1\nfloat4 main(float4 c : COLOR) : COLOR { return c; }",
	"static float g = 1; struct S { float4 a; }; float f(out float x) { x = 1; if (g > 0) { while (1) { g += 1; } } return 1; }\n"
	"float4 main(float4 c : COLOR) : COLOR { S s; s.a = c; float y; return f(y) + s.b; }",
	"float4 main(float4 c : COLOR) : COLOR { return c",
	"",
};
#define BROKEN ((int)(sizeof(kBroken) / sizeof(kBroken[0])))

int main(int argc, char **argv)
{
	int n = argc - 1;
	void **first = calloc((size_t)n, sizeof(void *));
	size_t *size = calloc((size_t)n, sizeof(size_t));
	char **src = calloc((size_t)n, sizeof(char *)), log[600];
	gxt_set_malloc(count_malloc, count_free);

	for (int i = 0; i < n; i++) {
		size_t k;
		vcgOptions o = { argv[i + 1], NULL, VCG_STAGE_AUTO, NULL, 0 };
		src[i] = load(argv[i + 1], &k);
		CHECK(src[i], "can't read %s", argv[i + 1]);
		if (!src[i])
			return 1;
		int r = vcgCompile(src[i], &o, &first[i], &size[i], log, sizeof(log));
		CHECK(r == 0 && first[i] && size[i], "%s: %s", argv[i + 1], log);
		CHECK(((uintptr_t)first[i] & 15) == 0, "not aligned");
		CHECK(g_live == 0 && g_bytes == 0, "%s leaves %ld blocks", argv[i + 1], g_live);
		if (!first[i])
			return 1;
		/* the committed build next to it */
		char ref[1024];
		snprintf(ref, sizeof(ref), "%.*s.gxp", (int)(strrchr(argv[i + 1], '.') - argv[i + 1]), argv[i + 1]);
		char *b = load(ref, &k);
		if (b)
			CHECK(k == size[i] && !memcmp(b, first[i], k), "%s differs from its .gxp", argv[i + 1]);
		free(b);
	}
	for (int i = n - 1; i >= 0; i--) {
		void *p = (void *)1;
		size_t k = 0;
		vcgOptions o = { argv[i + 1], NULL, VCG_STAGE_AUTO, NULL, 0 };
		CHECK(vcgCompile(kBroken[i % BROKEN], NULL, &p, &k, log, sizeof(log)) == -1 && !p, "a broken shader compiled");
		CHECK(!strncmp(log, "shader:", 7) && strstr(log, "error: "), "message '%s'", log);
		CHECK(g_live == 0, "an error leaves %ld blocks", g_live);
		CHECK(vcgCompile(src[i], &o, &p, &k, log, sizeof(log)) == 0, "%s: %s", argv[i + 1], log);
		CHECK(p && k == size[i] && !memcmp(p, first[i], k), "%s: other bytes the second time", argv[i + 1]);
		vcgFree(p);
	}

	/* Out of memory at every allocation of some shaders, some of the others. */
	long tried = 0;
	for (int i = 0; i < n; i += n / 6 + 1) {
		vcgOptions o = { argv[i + 1], NULL, VCG_STAGE_AUTO, NULL, 0 };
		g_failAt = 0x7FFFFFFF;
		g_count = 0;
		void *p;
		vcgCompile(src[i], &o, &p, NULL, NULL, 0);
		vcgFree(p);
		long all = g_count, step = all / 300 + 1;
		for (long at = 0; at < all; at += step) {
			g_failAt = at;
			g_count = 0;
			int r = vcgCompile(src[i], &o, &p, NULL, log, sizeof(log));
			CHECK(r == -1 && !p && strstr(log, "out of memory"), "%s, allocation %ld: %d '%s'", argv[i + 1], at, r, log);
			CHECK(g_live == 0, "out of memory leaves %ld blocks", g_live);
			tried++;
			if (g_fail > 10)
				return 1;
		}
		g_failAt = -1;
		size_t k = 0;
		CHECK(vcgCompile(src[i], &o, &p, &k, log, sizeof(log)) == 0 && k == size[i] && !memcmp(p, first[i], k),
		      "%s: other bytes after running out of memory", argv[i + 1]);
		vcgFree(p);
	}

	/* Options. */
	static const char kStage[] = "float4 main(float4 p : POSITION) : COLOR { return p; }";
	static const char kDef[] = "float4 main(float4 c : COLOR) : COLOR { return c * K; }\n"
	                           "float4 other(float4 c : COLOR) : COLOR { return c; }\n#pragma strange\n";
	static const char *const defs[] = { "K=0.25" };
	vcgOptions o = { "my", "other", VCG_STAGE_FRAGMENT, defs, 1 };
	void *p, *q;
	CHECK(vcgCompile(kDef, &o, &p, NULL, log, sizeof(log)) == 0 && strstr(log, "warning"), "options: %s", log);
	o.entry = NULL;
	CHECK(vcgCompile(kDef, &o, &q, NULL, log, sizeof(log)) == 0, "defines: %s", log);
	vcgFree(p);
	vcgFree(q);
	o.defineCount = 0;
	CHECK(vcgCompile(kDef, &o, &p, NULL, log, sizeof(log)) == -1 && !strncmp(log, "my:1: error", 11), "%s", log);
	o.stage = VCG_STAGE_VERTEX;
	CHECK(vcgCompile(kStage, &o, &p, NULL, log, sizeof(log)) == -1, "a vertex shader without a position");
	char tiny[8];
	CHECK(vcgCompile("x", NULL, &p, NULL, tiny, sizeof(tiny)) == -1 && strlen(tiny) == 7, "a short log");
	CHECK(vcgCompile(NULL, NULL, &p, NULL, log, sizeof(log)) == -1 && !p, "no source");
	vcgFree(NULL);

	for (int i = 0; i < n; i++) {
		vcgFree(first[i]);
		free(src[i]);
	}
	free(first);
	free(size);
	free(src);
	printf("%s: %d shaders, %ld times out of memory, at most %u KB in use\n", g_fail ? "FAIL" : "PASS", n, tried,
	       (unsigned int)(g_peak / 1024));
	return g_fail != 0;
}
