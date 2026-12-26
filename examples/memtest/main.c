/*
 * vgx GPU memory test pack.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Small vgxAlloc allocations share kernel memory blocks. Checks that the
 * GPU reads textures and draws targets correctly at any place in one,
 * that it doesn't write into the neighbors, that memory is reused and goes
 * back to the system, and how long it all takes. Results are written
 * before the next test starts:
 *   ux0:data/vgx/VGXA00001/results.txt  every launch
 *   ux0:data/vgx/VGXA00001/log.txt      relay runs (see vgx_test.h)
 *
 * A normal launch waits for START; a relay run saves "results".
 */
#include <stdarg.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <vgx.h>
#include <vgx2d.h>
#include <vgx_test.h>

#define TITLEID "VGXA00001"
#define RESULTS_DIR "ux0:data/vgx/" TITLEID
#define RESULTS_FILE RESULTS_DIR "/results.txt"

#define RGBA8 SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR

static void results_line(const char *fmt, ...)
{
	char line[256];
	va_list ap;
	va_start(ap, fmt);
	int n = sceClibVsnprintf(line, sizeof(line) - 1, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if (n > (int)sizeof(line) - 2)
		n = sizeof(line) - 2;
	line[n++] = '\n';

	SceUID fd = sceIoOpen(RESULTS_FILE, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
	if (fd >= 0) {
		sceIoWrite(fd, line, n);
		sceIoClose(fd);
	}
	line[n - 1] = '\0';
	vgxTestLog("%s", line);
}

static uint32_t g_seed = 1;

static uint32_t rnd(void)
{
	g_seed = g_seed * 1664525u + 1013904223u;
	return g_seed >> 8;
}

static int all_bytes(const void *p, int v, size_t n)
{
	const uint32_t want = (uint32_t)(v & 255) * 0x01010101u;
	const uint32_t *q = p;                /* sizes here are multiples of 4 */
	for (size_t i = 0; i < n / 4; i++)
		if (q[i] != want)
			return 0;
	return 1;
}

static const uint32_t *frame_pixels(unsigned int *stride)
{
	unsigned int w, h;
	void *data;
	return vgxTestGetLastFrame(&data, &w, &h, stride) < 0 ? NULL : data;
}

static void draw_at(vgxTexture *tex, float x, float y, float w, float h)
{
	const float xy[8] = { x, y, x + w, y, x + w, y + h, x, y + h };
	const float uv[8] = { 0, 0, 1, 0, 1, 1, 0, 1 };
	const uint32_t white[4] = { VGX2D_WHITE, VGX2D_WHITE, VGX2D_WHITE, VGX2D_WHITE };
	vgx2dDrawQuad(tex, xy, uv, white);
}

static void frame_end(void)
{
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
}

static void screen_begin(void)
{
	vgxFrameDrawOn(vgxGetScreen());
	vgx2dSetBlendMode(VGX_BLEND_NONE);
}

static void log_stats(const char *when)
{
	vgxMemStats r, v;
	vgxGetMemStats(VGX_MEM_RAM, &r);
	vgxGetMemStats(VGX_MEM_VRAM, &v);
	results_line("  %s: RAM %u KiB used in %u blocks of %u KiB; VRAM %u KiB used in %u blocks of %u KiB", when,
		(unsigned int)(r.used / 1024), r.blocks, (unsigned int)(r.reserved / 1024),
		(unsigned int)(v.used / 1024), v.blocks, (unsigned int)(v.reserved / 1024));
}

/* What was in use before a test must be all there is after it. */
static vgxMemStats g_before[2];

static void stats_begin(void)
{
	vgxGetMemStats(VGX_MEM_RAM, &g_before[0]);
	vgxGetMemStats(VGX_MEM_VRAM, &g_before[1]);
}

static int stats_changed(void)
{
	int bad = 0;
	for (int t = 0; t < 2; t++) {
		vgxMemStats s;
		vgxGetMemStats((vgxMemType)t, &s);
		bad |= memcmp(&s, &g_before[t], sizeof(s)) != 0;
	}
	if (bad)
		log_stats("not all given back");
	return bad;
}

/* ---- tests: each returns the number of things wrong ---------------------- */

#define MANY 1000

/* 1000 textures of 4 KiB in video memory: one block each would be 250 MB. */
static int test_many(void)
{
	static vgxTexture tex[MANY];
	static uint32_t px[32 * 32];
	int bad = 0, made = 0;
	vgxMemStats v;
	for (; made < MANY; made++) {
		if (vgxTextureInit(&tex[made], 32, 32, RGBA8, made & 1 ? VGX_TEX_SWIZZLED : VGX_TEX_LINEAR, VGX_MEM_VRAM) < 0)
			break;
		for (int k = 0; k < 32 * 32; k++)
			px[k] = 0xFF000000u | ((uint32_t)made * 0x10101u ^ 0x5500AAu);
		vgxTextureUpload(&tex[made], px, 0);
	}
	vgxGetMemStats(VGX_MEM_VRAM, &v);
	log_stats("1000 textures");
	if (made < MANY || v.reserved > 6 * 1024 * 1024) {
		results_line("  only %d made, or too much memory", made);
		bad++;
	}
	vgxFrameBegin();
	screen_begin();
	for (int i = 0; i < made; i++)
		draw_at(&tex[i], (float)(i % 50) * 10, (float)(i / 50) * 10, 8, 8);
	frame_end();
	unsigned int stride;
	const uint32_t *got = frame_pixels(&stride);
	for (int i = 0; got && i < made; i++) {
		uint32_t want = 0xFF000000u | ((uint32_t)i * 0x10101u ^ 0x5500AAu);
		int wrong = 0;
		for (int k = 0; k < 64; k++)
			wrong += got[(size_t)(i / 50 * 10 + k / 8) * stride + (size_t)(i % 50 * 10 + k % 8)] != want;
		if (wrong && ++bad <= 4)
			results_line("  texture %d: %d pixels wrong", i, wrong);
	}
	for (int i = 0; i < made; i++)
		vgxTextureFree(&tex[i]);
	return bad + !got;
}

/* Textures 64 bytes further into a block each time, linear and swizzled,
 * in both kinds of memory: every texel its own color. */
static int test_places(void)
{
	static uint32_t px[16 * 16];
	static vgxTexture tex[64];
	static void *gap[64];
	int bad = 0;
	for (int i = 0; i < 64; i++) {
		vgxMemType mem = i & 1 ? VGX_MEM_VRAM : VGX_MEM_RAM;
		gap[i] = vgxAlloc(mem, 64);
		if (!gap[i] || vgxTextureInit(&tex[i], 16, 16, RGBA8, i & 2 ? VGX_TEX_SWIZZLED : VGX_TEX_LINEAR, mem) < 0)
			return 1;
		for (int k = 0; k < 256; k++)
			px[k] = 0xFF000000u | (uint32_t)(i * 256 + k) * 37u;
		vgxTextureUpload(&tex[i], px, 0);
	}
	vgxFrameBegin();
	screen_begin();
	for (int i = 0; i < 64; i++)
		draw_at(&tex[i], (float)(i % 16) * 20, (float)(i / 16) * 20, 16, 16);
	frame_end();
	unsigned int stride;
	const uint32_t *got = frame_pixels(&stride);
	for (int i = 0; got && i < 64; i++) {
		int wrong = 0;
		for (int k = 0; k < 256; k++)
			wrong += got[(size_t)(i / 16 * 20 + k / 16) * stride + (size_t)(i % 16 * 20 + k % 16)] !=
				(0xFF000000u | (uint32_t)(i * 256 + k) * 37u);
		if (wrong && ++bad <= 4)
			results_line("  texture %d at %p: %d pixels wrong", i, tex[i].data, wrong);
	}
	for (int i = 0; i < 64; i++) {
		vgxTextureFree(&tex[i]);
		vgxFree(gap[i]);
	}
	return bad + !got;
}

/* Targets of odd and even sizes with memory on both sides of them. The
 * GPU must fill the target and leave the sides alone. */
static int test_targets(void)
{
	static const struct { unsigned int w, h, flags; vgxMemType mem; } k[] = {
		{ 64, 64, 0, VGX_MEM_VRAM }, { 60, 36, 0, VGX_MEM_VRAM }, { 33, 17, VGX_TARGET_DEPTH, VGX_MEM_VRAM },
		{ 100, 52, VGX_TARGET_DEPTH, VGX_MEM_RAM }, { 8, 8, 0, VGX_MEM_RAM }, { 128, 40, VGX_TARGET_DEPTH, VGX_MEM_VRAM },
	};
	enum { N = sizeof(k) / sizeof(k[0]), SIDE = 1024 };
	vgxTexture tex[N], paint;
	vgxRenderTarget *rt[N] = { 0 };
	uint8_t *side[N][4];
	uint32_t texel[4] = { 0xFF2040C0u, 0xFF2040C0u, 0xFF2040C0u, 0xFF2040C0u };
	int bad = 0;
	memset(tex, 0, sizeof(tex));
	if (vgxTextureInit(&paint, 2, 2, RGBA8, VGX_TEX_LINEAR, VGX_MEM_RAM) < 0)
		return 1;
	vgxTextureUpload(&paint, texel, 0);
	for (int i = 0; i < N; i++) {
		side[i][0] = vgxAlloc(k[i].mem, SIDE);
		int err = vgxTextureInit(&tex[i], k[i].w, k[i].h, RGBA8, VGX_TEX_LINEAR, k[i].mem);
		side[i][1] = vgxAlloc(k[i].mem, SIDE);
		side[i][2] = vgxAlloc(VGX_MEM_RAM, SIDE);
		if (err >= 0)
			err = vgxRenderTargetCreateFromTexture(&rt[i], &tex[i], k[i].flags);
		side[i][3] = vgxAlloc(VGX_MEM_RAM, SIDE);
		for (int s = 0; s < 4; s++)
			if (side[i][s])
				memset(side[i][s], 0x5A, SIDE);
			else
				bad++;
		if (err < 0) {
			results_line("  target %d: 0x%08X", i, (unsigned int)err);
			bad++;
		}
	}
	vgxFrameBegin();
	for (int i = 0; i < N; i++)
		if (rt[i]) {
			vgxFrameDrawOn(rt[i]);
			vgx2dSetBlendMode(VGX_BLEND_NONE);
			draw_at(&paint, -50, -50, 400, 400);
		}
	screen_begin();
	frame_end();
	for (int i = 0; i < N; i++) {
		int wrong = 0, hit = 0;
		for (unsigned int y = 0; rt[i] && y < k[i].h; y++)
			for (unsigned int x = 0; x < k[i].w; x++)
				wrong += *(const uint32_t *)((const uint8_t *)tex[i].data + y * tex[i].stride + x * 4) != texel[0];
		for (int s = 0; s < 4; s++)
			hit += side[i][s] && !all_bytes(side[i][s], 0x5A, SIDE);
		if (wrong || hit) {
			results_line("  target %ux%u: %d pixels wrong, %d of 4 neighbors overwritten", k[i].w, k[i].h, wrong, hit);
			bad++;
		}
	}
	for (int i = 0; i < N; i++) {
		if (rt[i])
			vgxRenderTargetDelete(rt[i]);
		vgxTextureFree(&tex[i]);
		for (int s = 0; s < 4; s++)
			vgxFree(side[i][s]);
	}
	vgxTextureFree(&paint);
	return bad;
}

/* Random allocations and frees, each filled with its own byte. */
static int test_random(void)
{
	static struct { void *p; size_t n; } a[300];
	int bad = 0;
	for (int step = 0; step < 4000; step++) {
		int i = (int)(rnd() % 300);
		if (a[i].p) {
			bad += !all_bytes(a[i].p, i, a[i].n);
			vgxFree(a[i].p);
			a[i].p = NULL;
			continue;
		}
		a[i].n = (1 + rnd() % (rnd() % 32 ? 500 : 20000)) * 4;
		a[i].p = vgxAlloc((vgxMemType)(rnd() >> 4 & 1), a[i].n);
		if (!a[i].p || !all_bytes(a[i].p, 0, a[i].n)) {
			bad++;
			continue;
		}
		memset(a[i].p, i, a[i].n);
	}
	log_stats("half way");
	for (int i = 0; i < 300; i++)
		if (a[i].p) {
			bad += !all_bytes(a[i].p, i, a[i].n);
			vgxFree(a[i].p);
			a[i].p = NULL;
		}
	return bad;
}

/* Take video memory until there is none, twice: as much the second time. */
static int test_full(void)
{
	static void *p[512];
	int count[2];
	for (int k = 0; k < 2; k++) {
		int n = 0;
		while (n < 512 && (p[n] = vgxAlloc(VGX_MEM_VRAM, 300 * 1024)) != NULL)
			n++;
		if (!k)
			log_stats("full");
		count[k] = n;
		while (n > 0)
			vgxFree(p[--n]);
	}
	results_line("  %d, then %d allocations of 300 KiB", count[0], count[1]);
	return count[0] != count[1] || count[0] < 100 || count[0] == 512;
}

static int test_speed(void)
{
	static void *p[2000];
	SceUInt64 t0 = sceKernelGetProcessTimeWide();
	int bad = 0;
	for (int i = 0; i < 2000; i++)
		bad += !(p[i] = vgxAlloc(VGX_MEM_RAM, 256));
	SceUInt64 t1 = sceKernelGetProcessTimeWide();
	for (int i = 0; i < 2000; i++)
		vgxFree(p[i]);
	SceUInt64 t2 = sceKernelGetProcessTimeWide();
	for (int i = 0; i < 100; i++) {
		p[i] = vgxAlloc(VGX_MEM_RAM, 1024 * 1024);
		bad += !p[i];
		vgxFree(p[i]);
	}
	SceUInt64 t3 = sceKernelGetProcessTimeWide();
	results_line("  2000 of 256 bytes: %u us to allocate, %u us to free; 100 of 1 MiB in a block each: %u us",
		(unsigned int)(t1 - t0), (unsigned int)(t2 - t1), (unsigned int)(t3 - t2));
	return bad;
}

static const struct { const char *name; int (*run)(void); } kTests[] = {
	{ "MANY TEXTURES", test_many },
	{ "ANY PLACE", test_places },
	{ "TARGETS AND NEIGHBORS", test_targets },
	{ "RANDOM", test_random },
	{ "FULL", test_full },
	{ "SPEED", test_speed },
};
#define TEST_COUNT ((int)(sizeof(kTests) / sizeof(kTests[0])))

int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0;
	int failed = TEST_COUNT;
	static int bad[TEST_COUNT];

	sceIoMkdir("ux0:data/vgx", 0777);
	sceIoMkdir(RESULTS_DIR, 0777);
	sceIoRemove(RESULTS_FILE);
	results_line("vgx memory tests, %d tests, %s launch", TEST_COUNT, relay ? "relay" : "normal");

	vgxInitParams p;
	vgxInitParamsDefault(&p);
	p.noSplash = 1; /* test pack: no start-up splash */
	int err = vgxInit(&p);
	results_line("vgxInit: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto exit;
	err = vgx2dInit();
	results_line("vgx2dInit: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto fini;
	vgxRenderTargetSetClear(vgxGetScreen(), VGX_CLEAR_ALL, 0x202028FF, 1.0f);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);
	log_stats("at the start");

	failed = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		/* Logged before it runs: if the GPU hangs, this is the last line. */
		results_line("TEST %d %s", i + 1, kTests[i].name);
		stats_begin();
		bad[i] = kTests[i].run();
		bad[i] += stats_changed();
		failed += bad[i] != 0;
		results_line("  %s", bad[i] ? "FAIL" : "PASS");
	}

	vgxFrameBegin();
	vgxFrameDrawOn(vgxGetScreen());
	vgx2dSetBlendMode(VGX_BLEND_ALPHA);
	vgx2dDrawTextf(NULL, 32, 16, 1.0f, VGX2D_WHITE, "VGX MEMORY TESTS  %d PASS  %d FAIL",
		TEST_COUNT - failed, failed);
	for (int i = 0; i < TEST_COUNT; i++)
		vgx2dDrawTextf(NULL, 32, 64 + (float)i * 32, 1.0f,
			bad[i] ? VGX2D_RGBA(255, 80, 70, 255) : VGX2D_RGBA(80, 230, 100, 255),
			"%d %s: %s", i + 1, kTests[i].name, bad[i] ? "FAIL" : "PASS");
	frame_end();
	results_line("DONE: %d of %d passed", TEST_COUNT - failed, TEST_COUNT);

	if (relay) {
		vgxTestScreenshot("results");
	} else {
		for (;;) {
			SceCtrlData pad;
			memset(&pad, 0, sizeof(pad));
			sceCtrlPeekBufferPositive(0, &pad, 1);
			if (pad.buttons & SCE_CTRL_START)
				break;
			sceKernelDelayThread(16 * 1000);
		}
	}

fini:
	vgxFinish();
	vgx2dFini();
	vgxFini();
exit:
	vgxTestEnd(failed);
	sceKernelExitProcess(0);
	return 0;
}
