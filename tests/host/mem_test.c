/*
 * Host test of vgx's GPU memory (src/vgx_mem.c) on stand-in kernel blocks:
 * small allocations share blocks, never overlap, stay mapped, come back
 * zeroed, and the blocks go back to the system.
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <stdio.h>
#include <string.h>
#include "vgx_internal.h"
#include "memblocks.h"

static int g_fail;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); g_fail++; } } while (0)

#define KIB 1024u
#define MIB (1024u * 1024u)

static int all(const void *p, int v, size_t n)
{
	const uint8_t *q = p;
	for (size_t i = 0; i < n; i++)
		if (q[i] != (uint8_t)v)
			return 0;
	return 1;
}

static int clean(void)
{
	return !memblocks.used[0] && !memblocks.used[1] && !memblocks.mapped && !memblocks.errors;
}

/* More than the old limit of 512, in far less memory. */
static void test_share(void)
{
	static void *p[4000];
	for (int t = 0; t < 2; t++) {
		for (int i = 0; i < 4000; i++) {
			p[i] = vgxAlloc((vgxMemType)t, 4 * KIB);
			CHECK(p[i] && (uintptr_t)p[i] % 64 == 0 && vgxGetAllocSize(p[i]) == 4 * KIB);
		}
		CHECK(memblocks.used[t] >= 4000 * 4 * KIB && memblocks.used[t] <= 4000 * 4 * KIB + 2 * MIB);
		vgxMemStats st;
		vgxGetMemStats((vgxMemType)t, &st);
		CHECK(st.used == 4000 * 4 * KIB && st.allocations == 4000);
		CHECK(st.reserved == memblocks.used[t] && st.blocks == memblocks.blocks[t]);
		for (int i = 0; i < 4000; i++)
			vgxFree(p[(i * 1237) % 4000]);
		CHECK(clean());
	}
	void *a = vgxAlloc(VGX_MEM_RAM, 1), *b = vgxAlloc(VGX_MEM_RAM, 65);
	CHECK(vgxGetAllocSize(a) == 64 && vgxGetAllocSize(b) == 128);
	vgxFree(a);
	vgxFree(b);
	CHECK(clean());
}

/* A big allocation doesn't reserve more than its rounding, and what the
 * rounding leaves over is used once the shared blocks are full. */
static void test_big(void)
{
	void *big = vgxAlloc(VGX_MEM_VRAM, 5 * MIB + 1);
	CHECK(big && memblocks.used[1] == 5 * MIB + 256 * KIB);
	void *mid = vgxAlloc(VGX_MEM_VRAM, 600 * KIB);
	CHECK(mid && memblocks.used[1] == 6 * MIB);
	void *small = vgxAlloc(VGX_MEM_VRAM, 100 * KIB);
	CHECK(small && memblocks.used[1] == 6 * MIB);
	vgxFree(big);
	vgxFree(mid);
	vgxFree(small);
	CHECK(clean());
	/* With no room for a whole shared block, take what is needed. */
	size_t keep = memblocks.limit[1];
	memblocks.limit[1] = 256 * KIB;
	void *last = vgxAlloc(VGX_MEM_VRAM, 100);
	CHECK(last && memblocks.used[1] == 256 * KIB);
	void *more = vgxAlloc(VGX_MEM_VRAM, 200 * KIB);
	CHECK(more && memblocks.used[1] == 256 * KIB);
	CHECK(vgxAlloc(VGX_MEM_VRAM, 100 * KIB) == NULL);
	vgxFree(last);
	vgxFree(more);
	memblocks.limit[1] = keep;
	CHECK(clean());
}

static void test_zeroed(void)
{
	uint8_t *keep = vgxAlloc(VGX_MEM_RAM, 64), *a = vgxAlloc(VGX_MEM_RAM, 1000), *c = vgxAlloc(VGX_MEM_RAM, 64);
	CHECK(all(a, 0, 1000));
	memset(a, 0xAB, vgxGetAllocSize(a));
	vgxFree(a);
	uint8_t *b = vgxAlloc(VGX_MEM_RAM, 500);
	CHECK(b == a && all(b, 0, vgxGetAllocSize(b)));
	uint8_t *rest = vgxAlloc(VGX_MEM_RAM, 400);
	CHECK(all(rest, 0, 400));
	vgxFree(b); vgxFree(rest); vgxFree(keep); vgxFree(c);
	CHECK(clean());
}

static void test_bad(void)
{
	uint8_t *a = vgxAlloc(VGX_MEM_RAM, 256), *b = vgxAlloc(VGX_MEM_RAM, 256);
	int x;
	vgxFree(NULL);
	vgxFree(&x);
	vgxFree(a + 64);
	CHECK(vgxGetAllocSize(a) == 256 && vgxGetAllocSize(a + 64) == 0 && vgxGetAllocSize(&x) == 0);
	vgxFree(a);
	vgxFree(a);
	CHECK(vgxGetAllocSize(a) == 0 && vgxGetAllocSize(b) == 256);
	vgxFree(b);
	CHECK(vgxAlloc(VGX_MEM_RAM, 0) == NULL && vgxAlloc(VGX_MEM_RAM, (size_t)-1) == NULL);
	CHECK(vgxAlloc(VGX_MEM_VRAM, (size_t)-1000) == NULL);
	memblocks.failMap = 1;
	CHECK(vgxAlloc(VGX_MEM_RAM, 64) == NULL && vgxAlloc(VGX_MEM_VRAM, 4 * MIB) == NULL);
	memblocks.failMap = 0;
	CHECK(clean());
}

/* Memory with its own attributes or for shader code stays on its own. */
static void test_own(void)
{
	unsigned int off;
	void *s = vgxAlloc(VGX_MEM_RAM, 64);
	void *r = vgxi_AllocMapped(VGX_MEM_RAM, 64, SCE_GXM_MEMORY_ATTRIB_READ);
	void *v = vgxi_VertexUsseAlloc(64, &off), *f = vgxi_FragmentUsseAlloc(64, &off);
	CHECK(s && r && v && f && memblocks.blocks[0] == 4);
	vgxFree(v);
	CHECK(memblocks.blocks[0] == 4);
	vgxi_VertexUsseFree(v);
	vgxi_FragmentUsseFree(f);
	vgxFree(r);
	vgxFree(s);
	CHECK(clean());
}

/* Something not freed before vgxFini sits in a block GXM no longer has
 * mapped: after the next vgxInit nothing new may go there. */
static void test_restart(void)
{
	void *left = vgxAlloc(VGX_MEM_RAM, 64);
	vgxi_MemFini();
	memblocks_unmap_all();
	void *p = vgxAlloc(VGX_MEM_RAM, 64);
	CHECK(p && memblocks_mapped(p, 64));
	vgxFree(p);
	vgxFree(left);
	CHECK(!memblocks.used[0]);
	memblocks.errors = 0;
}

/* Random allocations and frees, each filled with its own byte. */
static void test_random(void)
{
	static struct { uint8_t *p; size_t n; vgxMemType t; } a[600];
	uint32_t seed = 7;
	for (int step = 0; step < 40000; step++) {
		seed = seed * 1664525u + 1013904223u;
		int i = (int)(seed >> 8) % 600;
		if (a[i].p) {
			CHECK(all(a[i].p, i, a[i].n));
			vgxFree(a[i].p);
			a[i].p = NULL;
			continue;
		}
		seed = seed * 1664525u + 1013904223u;
		a[i].n = 1 + (seed >> 12) % ((seed >> 4 & 31) ? 3000 : 200000);
		a[i].t = (vgxMemType)(seed >> 9 & 1);
		a[i].p = vgxAlloc(a[i].t, a[i].n);
		CHECK(a[i].p && (uintptr_t)a[i].p % 64 == 0 && memblocks_mapped(a[i].p, a[i].n));
		if (!a[i].p)
			continue;
		CHECK(all(a[i].p, 0, a[i].n));
		memset(a[i].p, i, a[i].n);
	}
	for (int i = 0; i < 600; i++)
		if (a[i].p) {
			CHECK(all(a[i].p, i, a[i].n));
			vgxFree(a[i].p);
		}
	CHECK(clean());
}

int main(void)
{
	test_share();
	test_big();
	test_zeroed();
	test_bad();
	test_own();
	test_restart();
	test_random();
	if (g_fail) {
		printf("%d checks failed\n", g_fail);
		return 1;
	}
	printf("memory test: all checks passed\n");
	return 0;
}
