/*
 * vgx palette texture test pack.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Draws textures of 16 and 256 colors (P4 and P8) with random texels and
 * palettes and compares every pixel with the color it should be: linear
 * and swizzled, odd sizes, mipmaps, filtering, and one texture drawn with
 * several palettes in a frame. Results are written before the next test
 * starts:
 *   ux0:data/vgx/VGXO00001/results.txt  every launch
 *   ux0:data/vgx/VGXO00001/log.txt      relay runs (see vgx_test.h)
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

#define TITLEID "VGXO00001"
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

#define P4 SCE_GXM_TEXTURE_FORMAT_P4_ABGR
#define P8 SCE_GXM_TEXTURE_FORMAT_P8_ABGR
#define LIN VGX_TEX_LINEAR
#define SWZ VGX_TEX_SWIZZLED
#define MAX_SIDE 128

static uint32_t g_colors[256];
static uint8_t g_index[MAX_SIDE][MAX_SIDE];     /* texels as numbers */
static uint8_t g_packed[MAX_SIDE * (MAX_SIDE + 8)]; /* as uploads take them */

static uint32_t rnd32(void)
{
	return rnd() << 16 ^ rnd();
}

static void random_colors(uint32_t *c, unsigned int n)
{
	for (unsigned int i = 0; i < n; i++)
		c[i] = rnd32();
}

/* Random texels for a level, and upload them, extra bytes between rows. */
static int fill_level(vgxTexture *t, unsigned int level, unsigned int extra)
{
	unsigned int w = t->width >> level, h = t->height >> level;
	w = w ? w : 1;
	h = h ? h : 1;
	unsigned int row = t->paletteSize == 16 ? (w + 1) / 2 : w;
	unsigned int pitch = row + extra;
	memset(g_packed, 0xA5, sizeof(g_packed));
	for (unsigned int y = 0; y < h; y++)
		for (unsigned int x = 0; x < w; x++) {
			unsigned int v = rnd() % t->paletteSize;
			uint8_t *p = &g_packed[y * pitch + (t->paletteSize == 16 ? x / 2 : x)];
			g_index[y][x] = (uint8_t)v;
			if (t->paletteSize == 256)
				*p = (uint8_t)v;
			else
				*p = x & 1 ? (uint8_t)((*p & 15) | v << 4) : (uint8_t)((*p & 0xF0) | v);
		}
	return vgxTextureUploadLevel(t, level, g_packed, extra ? pitch : 0);
}

static void draw_at(const vgxTexture *tex, float x, float y, float w, float h, float reps)
{
	const float xy[8] = { x, y, x + w, y, x + w, y + h, x, y + h };
	const float uv[8] = { 0, 0, reps, 0, reps, reps, 0, reps };
	const uint32_t white[4] = { VGX2D_WHITE, VGX2D_WHITE, VGX2D_WHITE, VGX2D_WHITE };
	vgx2dDrawQuad(tex, xy, uv, white);
}

static void frame_begin(void)
{
	vgxFrameBegin();
	vgxFrameDrawOn(vgxGetScreen());
	vgx2dSetBlendMode(VGX_BLEND_NONE);
}

/* End the frame; its pixels, or NULL. */
static const uint32_t *frame_end(unsigned int *stride)
{
	unsigned int w, h;
	void *data;
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
	return vgxTestGetLastFrame(&data, &w, &h, stride) < 0 ? NULL : data;
}

/* The w x h pixels at (x0, y0) against g_index and palette c. */
static int compare(const uint32_t *px, unsigned int stride, int x0, int y0, int w, int h, int tw, int th,
                   const uint32_t *c, const char *what)
{
	int wrong = 0;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			uint32_t got = px[(size_t)(y0 + y) * stride + (size_t)(x0 + x)];
			unsigned int v = g_index[y % th][x % tw];
			if (got == c[v])
				continue;
			if (wrong++ >= 6)
				continue;
			/* Which color of the palette is it, if any? */
			int is = -1;
			for (int i = 0; i < 256 && is < 0; i++)
				is = c[i] == got ? i : -1;
			results_line("  %s (%d,%d): got %08X, color %d; want %08X, color %u", what, x, y,
				(unsigned int)got, is, (unsigned int)c[v], v);
		}
	if (wrong)
		results_line("  %s: %d of %d pixels wrong", what, wrong, w * h);
	return wrong != 0;
}

/* ---- tests: each returns the number of things wrong ---------------------- */

typedef struct { unsigned int w, h; vgxTexLayout layout; vgxMemType mem; unsigned int extra; } Shape;

/* Every shape in a frame of its own, twice across and down with REPEAT
 * where the sides are powers of two. */
static int shapes(SceGxmTextureFormat f, const Shape *k, int n)
{
	int bad = 0;
	for (int i = 0; i < n; i++) {
		char what[40];
		vgxTexture t;
		unsigned int stride;
		int pow2 = !(k[i].w & (k[i].w - 1)) && !(k[i].h & (k[i].h - 1)), reps = pow2 ? 2 : 1;
		sceClibSnprintf(what, sizeof(what), "%ux%u %s %s", k[i].w, k[i].h,
			k[i].layout == LIN ? "linear" : "swizzled", k[i].mem == VGX_MEM_VRAM ? "VRAM" : "RAM");
		int err = vgxTextureInit(&t, k[i].w, k[i].h, f, k[i].layout, k[i].mem);
		if (err < 0) {
			results_line("  %s: 0x%08X", what, (unsigned int)err);
			bad++;
			continue;
		}
		random_colors(g_colors, 256);
		err = fill_level(&t, 0, k[i].extra);
		err |= vgxTextureUploadPalette(&t, 0, g_colors, t.paletteSize);
		if (pow2)
			vgxTextureSetWrap(&t, SCE_GXM_TEXTURE_ADDR_REPEAT, SCE_GXM_TEXTURE_ADDR_REPEAT);
		int w = (int)k[i].w, h = (int)k[i].h;
		frame_begin();
		draw_at(&t, 0, 0, (float)(w * reps), (float)(h * reps), (float)reps);
		const uint32_t *px = frame_end(&stride);
		bad += err != 0 || !px || compare(px, stride, 0, 0, w * reps, h * reps, w, h, g_colors, what);
		vgxTextureFree(&t);
	}
	return bad;
}

static int test_p8(void)
{
	static const Shape k[] = { { 64, 64, LIN, VGX_MEM_VRAM, 0 }, { 33, 17, LIN, VGX_MEM_RAM, 0 }, { 100, 52, LIN, VGX_MEM_VRAM, 9 },
		{ 64, 64, SWZ, VGX_MEM_VRAM, 0 }, { 128, 32, SWZ, VGX_MEM_RAM, 5 }, { 16, 64, SWZ, VGX_MEM_VRAM, 0 }, { 2, 1, SWZ, VGX_MEM_RAM, 0 } };
	return shapes(P8, k, 7);
}

static int test_p4_linear(void)
{
	static const Shape k[] = { { 64, 64, LIN, VGX_MEM_VRAM, 0 }, { 32, 16, LIN, VGX_MEM_RAM, 3 }, { 8, 8, LIN, VGX_MEM_RAM, 0 },
		{ 100, 52, LIN, VGX_MEM_VRAM, 0 }, { 33, 17, LIN, VGX_MEM_RAM, 0 }, { 5, 3, LIN, VGX_MEM_VRAM, 2 } };
	return shapes(P4, k, 6);
}

static int test_p4_swizzled(void)
{
	static const Shape k[] = { { 64, 64, SWZ, VGX_MEM_VRAM, 0 }, { 8, 8, SWZ, VGX_MEM_RAM, 0 }, { 128, 32, SWZ, VGX_MEM_RAM, 5 },
		{ 16, 64, SWZ, VGX_MEM_VRAM, 0 }, { 2, 2, SWZ, VGX_MEM_RAM, 0 }, { 4, 1, SWZ, VGX_MEM_RAM, 0 }, { 1, 4, SWZ, VGX_MEM_RAM, 0 } };
	return shapes(P4, k, 7);
}

/* Every level with its own texels, drawn at its own size. */
static int test_mips(void)
{
	static const struct { unsigned int w, h; SceGxmTextureFormat f; vgxTexLayout l; } k[] = {
		{ 64, 64, P8, LIN }, { 64, 64, P8, SWZ }, { 64, 16, P8, SWZ }, { 60, 36, P8, LIN },
		{ 64, 64, P4, LIN }, { 64, 64, P4, SWZ }, { 16, 64, P4, SWZ }, { 60, 36, P4, LIN },
	};
	int bad = 0;
	for (int i = 0; i < 8; i++) {
		vgxTexture t;
		unsigned int stride;
		if (vgxTextureInitMips(&t, k[i].w, k[i].h, k[i].f, k[i].l, VGX_MEM_VRAM, 0) < 0) {
			bad++;
			continue;
		}
		vgxTextureSetLod(&t, SCE_GXM_TEXTURE_MIP_FILTER_DISABLED, 0);
		random_colors(g_colors, 256);
		vgxTextureUploadPalette(&t, 0, g_colors, t.paletteSize);
		uint32_t seed = g_seed;
		for (unsigned int l = 0; l < t.mipCount; l++)
			fill_level(&t, l, 0);
		frame_begin();
		for (unsigned int l = 0; l < t.mipCount; l++) {
			unsigned int w = k[i].w >> l, h = k[i].h >> l;
			draw_at(&t, (float)l * 80, 0, (float)(w ? w : 1), (float)(h ? h : 1), 1);
		}
		const uint32_t *px = frame_end(&stride);
		g_seed = seed;
		for (unsigned int l = 0; px && l < t.mipCount; l++) {
			int w = (int)(k[i].w >> l), h = (int)(k[i].h >> l);
			char what[48];
			w = w ? w : 1;
			h = h ? h : 1;
			fill_level(&t, l, 0); /* the same texels again, for g_index */
			sceClibSnprintf(what, sizeof(what), "%s %s %ux%u level %u", k[i].f == P4 ? "P4" : "P8",
				k[i].l == LIN ? "linear" : "swizzled", k[i].w, k[i].h, l);
			bad += compare(px, stride, (int)l * 80, 0, w, h, w, h, g_colors, what);
		}
		bad += !px;
		vgxTextureFree(&t);
	}
	return bad;
}

/* Linear filtering mixes the colors, not their numbers: the same as an
 * RGBA8 texture with the same picture. */
static int test_filter(void)
{
	static uint32_t rgba[32 * 32];
	int bad = 0;
	for (int i = 0; i < 4; i++) {
		SceGxmTextureFormat f = i & 1 ? P4 : P8;
		vgxTexture t, c;
		unsigned int stride;
		int most = 0;
		if (vgxTextureInit(&t, 32, 32, f, i & 2 ? SWZ : LIN, VGX_MEM_VRAM) < 0)
			return bad + 1;
		if (vgxTextureInit(&c, 32, 32, RGBA8, i & 2 ? SWZ : LIN, VGX_MEM_VRAM) < 0) {
			vgxTextureFree(&t);
			return bad + 1;
		}
		random_colors(g_colors, 256);
		vgxTextureUploadPalette(&t, 0, g_colors, t.paletteSize);
		fill_level(&t, 0, 0);
		for (int k = 0; k < 32 * 32; k++)
			rgba[k] = g_colors[g_index[k / 32][k % 32]];
		vgxTextureUpload(&c, rgba, 0);
		vgxTextureSetFilter(&t, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
		vgxTextureSetFilter(&c, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
		frame_begin();
		draw_at(&t, 0, 0, 100, 100, 1);
		draw_at(&c, 128, 0, 100, 100, 1);
		const uint32_t *px = frame_end(&stride);
		for (int k = 0; px && k < 100 * 100 * 4; k++) {
			const uint8_t *p = (const uint8_t *)(px + (size_t)(k / 400) * stride) + k % 400;
			int d = p[0] - p[128 * 4];
			d = d < 0 ? -d : d;
			most = d > most ? d : most;
		}
		results_line("  %s %s: at most %d from RGBA8", f == P4 ? "P4" : "P8", i & 2 ? "swizzled" : "linear", most);
		bad += !px || most > 2;
		vgxTextureFree(&t);
		vgxTextureFree(&c);
	}
	return bad;
}

/* One texture in five palettes in one frame: its own, another texture's,
 * two from vgxAlloc and one built for this frame. */
static int test_swap(void)
{
	int bad = 0;
	for (int i = 0; i < 2; i++) {
		SceGxmTextureFormat f = i ? P8 : P4;
		static uint32_t want[5][256];
		vgxTexture t, other;
		unsigned int stride;
		uint32_t *two = vgxAlloc(VGX_MEM_RAM, 2 * 1024);
		int err = vgxTextureInit(&t, 64, 64, f, SWZ, VGX_MEM_VRAM);
		err |= vgxTextureInit(&other, 8, 8, f, LIN, VGX_MEM_RAM);
		if (err < 0 || !two)
			return 1;
		fill_level(&t, 0, 0);
		for (int k = 0; k < 5; k++)
			random_colors(want[k], 256);
		vgxTextureUploadPalette(&t, 0, want[0], t.paletteSize);
		vgxTextureUploadPalette(&other, 0, want[1], other.paletteSize);
		memcpy(two, want[2], 1024);
		memcpy(two + 256, want[3], 1024);
		frame_begin();
		void *now = vgxFrameAlloc(1024, 64);
		if (now)
			memcpy(now, want[4], 1024);
		const void *use[5] = { NULL, other.palette, two, two + 256, now };
		for (int k = 0; k < 5; k++) {
			bad += vgxTextureUsePalette(&t, use[k]) != 0;
			draw_at(&t, (float)k * 80, 0, 64, 64, 1);
		}
		bad += vgxTextureUsePalette(&t, NULL) != 0;
		draw_at(&t, 400, 0, 64, 64, 1);
		const uint32_t *px = frame_end(&stride);
		for (int k = 0; px && k < 6; k++) {
			char what[32];
			sceClibSnprintf(what, sizeof(what), "%s palette %d", i ? "P8" : "P4", k + 1);
			bad += compare(px, stride, k * 80, 0, 64, 64, 64, 64, want[k % 5], what);
		}
		bad += !px || !now;
		vgxTextureFree(&t);
		vgxTextureFree(&other);
		vgxFree(two);
	}
	return bad;
}

/* Some colors changed between frames, and the other byte order. */
static int test_change(void)
{
	vgxTexture t;
	unsigned int stride;
	int bad = 0;
	if (vgxTextureInit(&t, 64, 64, P8, LIN, VGX_MEM_VRAM) < 0)
		return 1;
	random_colors(g_colors, 256);
	fill_level(&t, 0, 0);
	vgxTextureUploadPalette(&t, 0, g_colors, 256);
	for (int f = 0; f < 4; f++) {
		random_colors(g_colors + f * 50, 30);
		bad += vgxTextureUploadPalette(&t, (unsigned int)f * 50, g_colors + f * 50, 30) != 0;
		frame_begin();
		draw_at(&t, 0, 0, 64, 64, 1);
		const uint32_t *px = frame_end(&stride);
		bad += !px || compare(px, stride, 0, 0, 64, 64, 64, 64, g_colors, "changed");
	}
	vgxTextureFree(&t);
	return bad;
}

/* 512x512 of each kind: memory taken, and time to draw it 20 times. */
static int test_size(void)
{
	static const struct { const char *name; SceGxmTextureFormat f; size_t bytes; } k[3] = {
		{ "RGBA8", RGBA8, 1024 * 1024 }, { "P8", P8, 256 * 1024 + 1024 }, { "P4", P4, 128 * 1024 + 64 },
	};
	int bad = 0;
	for (int i = 0; i < 3; i++) {
		vgxTexture t;
		vgxMemStats a, b;
		vgxGetMemStats(VGX_MEM_VRAM, &a);
		if (vgxTextureInit(&t, 512, 512, k[i].f, SWZ, VGX_MEM_VRAM) < 0)
			return 1;
		vgxGetMemStats(VGX_MEM_VRAM, &b);
		SceUInt64 t0 = 0;
#ifdef __vita__
		enum { FRAMES = 30, LAYERS = 20 };
#else
		enum { FRAMES = 1, LAYERS = 1 }; /* tests/host: the time means nothing there */
#endif
		for (int f = -1; f < FRAMES; f++) {
			if (f == 0)
				t0 = sceKernelGetProcessTimeWide();
			unsigned int stride;
			vgxSetVsync(0);
			frame_begin();
			vgx2dSetBlendMode(VGX_BLEND_ALPHA);
			for (int l = 0; l < LAYERS; l++)
				draw_at(&t, 0, 0, 512, 512, 1);
			frame_end(&stride);
		}
		unsigned int us = (unsigned int)((sceKernelGetProcessTimeWide() - t0) / FRAMES);
		vgxSetVsync(1);
		results_line("  %s: %u KiB, 20 layers %u us", k[i].name, (unsigned int)((b.used - a.used) / 1024), us);
		bad += b.used - a.used != k[i].bytes;
		vgxTextureFree(&t);
	}
	return bad;
}

static int test_refused(void)
{
	static uint32_t c[4];
	vgxTexture t;
	vgxRenderTarget *rt = NULL;
	int got[7], bad = 0;
	got[0] = vgxTextureInit(&t, 100, 52, P4, SWZ, VGX_MEM_RAM);
	if (vgxTextureInitMips(&t, 8, 8, P8, LIN, VGX_MEM_RAM, 0) < 0)
		return 1;
	got[1] = vgxTextureGenerateMips(&t);
	got[2] = vgxTextureUploadPalette(&t, 253, c, 4);
	got[3] = vgxTextureUsePalette(&t, t.palette + 1);
	got[4] = vgxRenderTargetCreateFromTexture(&rt, &t, 0);
	vgxTextureFree(&t);
	if (vgxTextureInit(&t, 8, 8, RGBA8, LIN, VGX_MEM_RAM) < 0)
		return 1;
	got[5] = vgxTextureUploadPalette(&t, 0, c, 4);
	got[6] = vgxTextureUsePalette(&t, NULL);
	vgxTextureFree(&t);
	for (int i = 0; i < 7; i++)
		if (got[i] >= 0) {
			results_line("  call %d was not refused", i);
			bad++;
		}
	return bad;
}

static const struct { const char *name; int (*run)(void); } kTests[] = {
	{ "256 COLORS", test_p8 },
	{ "16 COLORS, LINEAR", test_p4_linear },
	{ "16 COLORS, SWIZZLED", test_p4_swizzled },
	{ "MIPMAPS", test_mips },
	{ "FILTER", test_filter },
	{ "PALETTE SWAP", test_swap },
	{ "CHANGED COLORS", test_change },
	{ "MEMORY AND TIME", test_size },
	{ "REFUSED", test_refused },
};
#define TEST_COUNT ((int)(sizeof(kTests) / sizeof(kTests[0])))

/* A picture for the result screen: one 16-color ball in four palettes. */
static void draw_balls(vgxTexture *t)
{
	static const uint8_t tint[4][3] = { { 255, 70, 60 }, { 70, 220, 90 }, { 80, 140, 255 }, { 255, 210, 60 } };
	for (int k = 0; k < 4; k++) {
		uint32_t *c = vgxFrameAlloc(16 * 4, 64);
		if (!c)
			return;
		c[0] = 0;
		for (uint32_t i = 1; i < 16; i++)
			c[i] = 0xFF000000u | tint[k][2] * i / 15 << 16 | tint[k][1] * i / 15 << 8 | tint[k][0] * i / 15;
		vgxTextureUsePalette(t, c);
		draw_at(t, 400 + (float)k * 136, 72, 128, 128, 1);
	}
}

static int make_ball(vgxTexture *t)
{
	static uint8_t px[64 * 32];
	for (int i = 0; i < 64 * 64; i++) {
		int x = i % 64 - 32, y = i / 64 - 32, lx = x + 10, ly = y + 12;
		int v = x * x + y * y < 30 * 30 ? 15 - (lx * lx + ly * ly) / 150 : 0;
		v = x * x + y * y < 30 * 30 && v < 2 ? 2 : v;
		px[i / 2] |= (uint8_t)(v << (i & 1) * 4);
	}
	int err = vgxTextureInit(t, 64, 64, P4, SWZ, VGX_MEM_VRAM);
	return err < 0 ? err : vgxTextureUpload(t, px, 0);
}
int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0;
	int failed = TEST_COUNT;
	static int bad[TEST_COUNT];

	sceIoMkdir("ux0:data/vgx", 0777);
	sceIoMkdir(RESULTS_DIR, 0777);
	sceIoRemove(RESULTS_FILE);
	results_line("vgx palette tests, %d tests, %s launch", TEST_COUNT, relay ? "relay" : "normal");

	vgxInitParams p;
	vgxInitParamsDefault(&p);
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

	failed = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		/* Logged before it runs: if the GPU hangs, this is the last line. */
		results_line("TEST %d %s", i + 1, kTests[i].name);
		bad[i] = kTests[i].run();
		failed += bad[i] != 0;
		results_line("  %s", bad[i] ? "FAIL" : "PASS");
	}

	vgxTexture ball;
	int balls = make_ball(&ball) >= 0;
	frame_begin();
	vgx2dSetBlendMode(VGX_BLEND_ALPHA);
	if (balls) {
		vgx2dDrawText(NULL, 400, 48, 1.0f, VGX2D_WHITE, "one 16-color texture, four palettes");
		draw_balls(&ball);
	}
	vgx2dDrawTextf(NULL, 32, 16, 1.0f, VGX2D_WHITE, "VGX PALETTE TESTS  %d PASS  %d FAIL",
		TEST_COUNT - failed, failed);
	for (int i = 0; i < TEST_COUNT; i++)
		vgx2dDrawTextf(NULL, 32, 64 + (float)i * 32, 1.0f,
			bad[i] ? VGX2D_RGBA(255, 80, 70, 255) : VGX2D_RGBA(80, 230, 100, 255),
			"%d %s: %s", i + 1, kTests[i].name, bad[i] ? "FAIL" : "PASS");
	unsigned int stride;
	frame_end(&stride);
	if (balls)
		vgxTextureFree(&ball);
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
