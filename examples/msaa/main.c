/*
 * vgx MSAA test pack.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Draws the same shapes on targets without MSAA, with 2X and with 4X, and
 * checks the texels the GPU wrote: how many steps the edges have, that
 * depth, stencil and blending work per sample, and that sizes, formats and
 * the screen itself behave. The screen runs at 2X for the first test and
 * at 4X for the others. Results are written before the next test starts:
 *   ux0:data/vgx/VGXE00001/results.txt  every launch
 *   ux0:data/vgx/VGXE00001/log.txt      relay runs (see vgx_test.h)
 *
 * A normal launch waits for START; a relay run saves "results".
 *
 * Shaders are vita2d's compiled color_v and color_f (MIT, Sergi Granell),
 * used unchanged.
 */
#include <stdarg.h>
#include <stddef.h>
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

#define TITLEID "VGXE00001"
#define RESULTS_DIR "ux0:data/vgx/" TITLEID
#define RESULTS_FILE RESULTS_DIR "/results.txt"

#define RGBA8 SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR

extern const unsigned char color_v_gxp[], color_f_gxp[];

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

/* ---- targets and drawing ------------------------------------------------ */

typedef struct { vgxTexture tex; vgxRenderTarget *rt; } Target;
typedef struct { float x, y, z; uint8_t c[4]; } Vertex;

static const char *const kModeName[3] = { "no MSAA", "2X", "4X" };
static const unsigned int kModeFlag[3] = { 0, VGX_TARGET_MSAA_2X, VGX_TARGET_MSAA_4X };
static const int kSamples[3] = { 1, 2, 4 };

static vgxProgram g_color;
static Target g_t[3];       /* 64x64 with depth and stencil, one per mode */
static uint32_t g_shape[3][64 * 64]; /* what draw_shape gave in each */

static const uint8_t kWhite[4] = { 255, 255, 255, 255 };
static const uint8_t kRed[4]   = { 255, 0, 0, 255 };
static const uint8_t kGreen[4] = { 0, 255, 0, 255 };
static const uint8_t kHalf[4]  = { 255, 255, 255, 128 };
static const uint8_t kDim[4]   = { 200, 200, 200, 255 };

static int target_make(Target *t, unsigned int w, unsigned int h, SceGxmTextureFormat fmt, unsigned int flags)
{
	memset(t, 0, sizeof(*t));
	int err = vgxTextureInit(&t->tex, w, h, fmt, VGX_TEX_LINEAR, VGX_MEM_VRAM);
	if (err >= 0) {
		/* A marker, so texels the GPU never wrote stand out. */
		memset(t->tex.data, 0x5A, (size_t)t->tex.stride * h);
		err = vgxRenderTargetCreateFromTexture(&t->rt, &t->tex, flags);
	}
	if (err < 0)
		results_line("  target %ux%u flags %u: 0x%08X", w, h, flags, (unsigned int)err);
	else
		vgxRenderTargetSetClear(t->rt, VGX_CLEAR_ALL, 0x000000FF, 1.0f);
	return err;
}

static void target_free(Target *t)
{
	if (t->rt)
		vgxRenderTargetDelete(t->rt);
	vgxTextureFree(&t->tex);
	memset(t, 0, sizeof(*t));
}

/* vgxFrameDrawOn, plain state, and pixel coordinates (y down). */
static int draw_on(vgxRenderTarget *rt)
{
	int err = vgxFrameDrawOn(rt);
	if (err < 0)
		results_line("  vgxFrameDrawOn: 0x%08X", (unsigned int)err);
	const float m[16] = {
		2.0f / (float)vgxRenderTargetGetWidth(rt), 0, 0, 0,
		0, -2.0f / (float)vgxRenderTargetGetHeight(rt), 0, 0,
		0, 0, 1, 0,
		-1, 1, 0, 1,
	};
	vgxProgramSetUniformByName(&g_color, VGX_STAGE_VERTEX, "wvp", 16, m);
	vgxSetBlendMode(VGX_BLEND_NONE);
	vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
	vgxSetDepthWrite(1);
	vgxSetCullMode(VGX_CULL_NONE);
	vgxSetStencilTest(0);
	return err;
}

/* n corners (x, y, z each) as a triangle strip. */
static void strip(const float *xyz, unsigned int n, const uint8_t c[4])
{
	Vertex *v = vgxFrameAlloc(n * sizeof(Vertex), 16);
	if (!v)
		return;
	for (unsigned int i = 0; i < n; i++) {
		v[i].x = xyz[i * 3];
		v[i].y = xyz[i * 3 + 1];
		v[i].z = xyz[i * 3 + 2];
		memcpy(v[i].c, c, 4);
	}
	vgxBindProgram(&g_color);
	vgxBindVertexBuffer(0, v);
	int err = vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, n);
	if (err < 0)
		results_line("  draw: 0x%08X", (unsigned int)err);
}

static void rect(float x0, float y0, float x1, float y1, const uint8_t c[4])
{
	const float v[12] = { x0, y0, 0, x1, y0, 0, x0, y1, 0, x1, y1, 0 };
	strip(v, 4, c);
}

/* A triangle whose edges have three different slopes. */
static void draw_shape(float x, float y, const uint8_t c[4])
{
	const float v[9] = { x + 5, y + 7, 0, x + 59, y + 22, 0, x + 18, y + 58, 0 };
	strip(v, 3, c);
}

/* End the frame, with something on the screen, and wait for it. */
static void frame_show(void)
{
	draw_on(vgxGetScreen());
	vgx2dSetBlendMode(VGX_BLEND_NONE);
	for (int m = 0; m < 3; m++)
		vgx2dDrawTexture(&g_t[m].tex, 32 + (float)m * 96, 32, VGX2D_WHITE);
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
}

static uint32_t texel32(const vgxTexture *t, int x, int y)
{
	return *(const uint32_t *)((const uint8_t *)t->data + (size_t)y * t->stride + (size_t)x * 4);
}

static int channel(const vgxTexture *t, int x, int y, int c)
{
	return (int)(texel32(t, x, y) >> (c * 8) & 255);
}

static int is_close(int got, int want)
{
	return got - want <= 3 && want - got <= 3;
}

/* Log the texel unless its red is want (alpha is always 255 here). */
static int expect(const char *what, int m, const vgxTexture *t, int x, int y, int want)
{
	int got = channel(t, x, y, 0);
	if (is_close(got, want) && channel(t, x, y, 3) == 255)
		return 0;
	results_line("  %s, %s at (%d,%d): got %08X, want red %d", what, kModeName[m], x, y,
		(unsigned int)texel32(t, x, y), want);
	return 1;
}

/* Every value must be a whole number of samples, and each number of
 * samples between none and all must turn up. */
static int check_steps(const char *what, int m, const uint32_t *px, size_t stride, int c)
{
	int count[5] = { 0 }, odd = 0, bad = 0, n = kSamples[m];
	for (int y = 0; y < 64; y++)
		for (int x = 0; x < 64; x++) {
			int v = (int)(px[(size_t)y * stride + (size_t)x] >> (c * 8) & 255);
			int k = (v * n + 127) / 255;
			if (is_close(v, k * 255 / n))
				count[k]++;
			else
				odd++;
		}
	results_line("  %s, %s: texels with 0 to %d samples covered: %d %d %d %d %d; other values %d", what,
		kModeName[m], n, count[0], count[1], count[2], count[3], count[4], odd);
	bad += odd != 0 || count[0] < 500 || count[n] < 500;
	for (int k = 1; k < n; k++)
		bad += count[k] < 5;
	return bad;
}

/* ---- tests: each returns the number of things wrong ---------------------- */

/* The three targets in one frame, with one program, and what they hold. */
static int shapes_draw(void)
{
	int bad = 0;
	vgxFrameBegin();
	for (int m = 0; m < 3; m++) {
		bad += draw_on(g_t[m].rt) < 0;
		draw_shape(0, 0, kWhite);
	}
	frame_show();
	for (int m = 0; m < 3; m++)
		for (int y = 0; y < 64; y++)
			memcpy(g_shape[m] + y * 64, (const uint8_t *)g_t[m].tex.data + (size_t)y * g_t[m].tex.stride, 256);
	return bad;
}

/* The same shape straight on the screen, over both display buffers. */
static int screen_test(int m)
{
	int bad = shapes_draw(), wrong = 0;
	for (int f = 0; f < 3; f++) {
		vgxFrameBegin();
		draw_on(vgxGetScreen());
		draw_shape(64, 96, kWhite);
		vgxFrameEnd();
		vgxTestFrame();
		vgxFinish();
		unsigned int w, h, stride;
		void *data;
		if (vgxTestGetLastFrame(&data, &w, &h, &stride) < 0)
			return 1;
		const uint32_t *px = (const uint32_t *)data + 96 * stride + 64;
		if (f == 0)
			bad += check_steps("screen", m, px, stride, 0);
		for (int y = 0; y < 64; y++)
			for (int x = 0; x < 64; x++)
				wrong += (px[(size_t)y * stride + (size_t)x] & 0xFF) != (g_shape[m][y * 64 + x] & 0xFF);
	}
	results_line("  screen against a %s target: %d of %d pixels differ", kModeName[m], wrong, 3 * 64 * 64);
	return bad + (wrong != 0);
}

static int test_screen2(void) { return screen_test(1); }
static int test_screen4(void) { return screen_test(2); }

static int test_edges(void)
{
	int bad = shapes_draw();
	for (int m = 0; m < 3; m++)
		bad += check_steps("edges", m, g_shape[m], 64, 0);
	return bad;
}

/* Rectangles that start part of the way into a pixel. Sixteen starts
 * across and down show where the samples are; half way must cover half. */
static int test_halves(void)
{
	int bad = 0;
	for (int down = 0; down < 2; down++) {
		vgxFrameBegin();
		for (int m = 0; m < 3; m++) {
			draw_on(g_t[m].rt);
			for (int k = 0; k < 16; k++) {
				float a = 10 + ((float)k + 0.5f) / 16, b = (float)k * 4;
				if (down)
					rect(b, a, b + 4, 40, kWhite);
				else
					rect(a, b, 40, b + 4, kWhite);
			}
		}
		frame_show();
		for (int m = 0; m < 3; m++) {
			int v[16];
			for (int k = 0; k < 16; k++) {
				int b = k * 4 + 2;
				v[k] = (channel(&g_t[m].tex, down ? b : 10, down ? 10 : b, 0) * kSamples[m] + 127) / 255;
				bad += expect("next pixel", m, &g_t[m].tex, down ? b : 11, down ? 11 : b, 255);
				bad += expect("pixel before", m, &g_t[m].tex, down ? b : 9, down ? 9 : b, 0);
				bad += k > 0 && v[k] > v[k - 1];
			}
			results_line("  %s, %s: samples covered from each 16th on: %d%d%d%d %d%d%d%d %d%d%d%d %d%d%d%d",
				down ? "down" : "across", kModeName[m], v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7],
				v[8], v[9], v[10], v[11], v[12], v[13], v[14], v[15]);
			bad += v[0] != kSamples[m] || v[15] != 0;
			if (m)
				bad += v[7] != kSamples[m] / 2 || v[8] != kSamples[m] / 2;
		}
	}
	return bad;
}

/* Two planes that cut through each other along a slanted line: only a
 * depth value per sample makes that line smooth. */
static int test_depth(void)
{
	static const float a[12] = { 0, 0, -0.6f, 64, 0, 0.4f, 0, 64, -0.3f, 64, 64, 0.7f };
	static const float b[12] = { 0, 0, 0.6f, 64, 0, -0.4f, 0, 64, 0.3f, 64, 64, -0.7f };
	int bad = 0;
	vgxFrameBegin();
	for (int m = 0; m < 3; m++) {
		draw_on(g_t[m].rt);
		strip(a, 4, kRed);
		strip(b, 4, kGreen);
	}
	frame_show();
	for (int m = 0; m < 3; m++) {
		int mixed = 0, odd = 0;
		for (int y = 0; y < 64; y++)
			for (int x = 0; x < 64; x++) {
				int r = channel(&g_t[m].tex, x, y, 0), g = channel(&g_t[m].tex, x, y, 1);
				odd += !is_close(r + g, 255);
				mixed += r > 10 && g > 10;
			}
		results_line("  %s: %d texels on the cut hold both colors", kModeName[m], mixed);
		bad += odd != 0 || (m ? mixed < 20 : mixed != 0);
		bad += expect("near side", m, &g_t[m].tex, 4, 32, 255);
		bad += expect("far side", m, &g_t[m].tex, 60, 32, 0);
	}
	return bad;
}

/* The shape stored in the stencil buffer only, then a full rectangle
 * through it: the same picture as drawing the shape. */
static int test_stencil(void)
{
	int bad = shapes_draw();
	SceGxmBlendInfo none;
	memset(&none, 0, sizeof(none));
	none.colorMask = SCE_GXM_COLOR_MASK_NONE;
	none.colorSrc = none.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
	vgxFrameBegin();
	for (int m = 0; m < 3; m++) {
		draw_on(g_t[m].rt);
		vgxSetStencilTest(1);
		vgxSetStencilFunc(VGX_FACE_BOTH, SCE_GXM_STENCIL_FUNC_ALWAYS, 1, 0xFF, 0xFF);
		vgxSetStencilOp(VGX_FACE_BOTH, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_REPLACE);
		vgxSetBlendInfo(&none);
		draw_shape(0, 0, kWhite);
		vgxSetBlendInfo(NULL);
		vgxSetStencilFunc(VGX_FACE_BOTH, SCE_GXM_STENCIL_FUNC_EQUAL, 1, 0xFF, 0xFF);
		vgxSetStencilOp(VGX_FACE_BOTH, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP);
		rect(0, 0, 64, 64, kWhite);
		vgxSetStencilTest(0);
	}
	frame_show();
	for (int m = 0; m < 3; m++) {
		int wrong = 0;
		for (int y = 0; y < 64; y++)
			for (int x = 0; x < 64; x++)
				wrong += texel32(&g_t[m].tex, x, y) != g_shape[m][y * 64 + x];
		results_line("  %s: %d texels differ from the shape", kModeName[m], wrong);
		bad += wrong != 0;
	}
	return bad;
}

/* Blending on half covered pixels, and two rectangles added together that
 * meet inside a pixel: no gap and no overlap there. */
static int test_blend(void)
{
	int bad = 0;
	vgxFrameBegin();
	for (int m = 0; m < 3; m++) {
		draw_on(g_t[m].rt);
		vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
		vgxSetBlendMode(VGX_BLEND_ALPHA);
		rect(8.5f, 4, 40, 20, kHalf);
		vgxSetBlendMode(VGX_BLEND_ADD);
		rect(8, 36, 24.5f, 52, kDim);
		rect(24.5f, 36, 40, 52, kDim);
	}
	frame_show();
	for (int m = 0; m < 3; m++) {
		const vgxTexture *t = &g_t[m].tex;
		int in = channel(t, 20, 12, 0), edge = channel(t, 8, 12, 0);
		int seam = channel(t, 24, 44, 0), side = channel(t, 16, 44, 0);
		results_line("  %s: half see-through %d, its edge %d; added %d, where they meet %d", kModeName[m],
			in, edge, side, seam);
		bad += !is_close(in, 128) || !is_close(side, 200) || !is_close(seam, 200);
		if (m)
			bad += !is_close(edge, 64);
	}
	return bad;
}

/* A second frame without a clear keeps the finished picture. */
static int test_keep(void)
{
	int bad = shapes_draw();
	vgxFrameBegin();
	for (int m = 0; m < 3; m++) {
		vgxRenderTargetSetClear(g_t[m].rt, VGX_CLEAR_DEPTH, 0, 1.0f);
		draw_on(g_t[m].rt);
		rect(44, 44, 64, 64, kDim);
	}
	frame_show();
	for (int m = 0; m < 3; m++) {
		int wrong = 0;
		for (int y = 0; y < 64; y++)
			for (int x = 0; x < 64; x++)
				if (x < 44 || y < 44)
					wrong += !is_close(channel(&g_t[m].tex, x, y, 0), (int)(g_shape[m][y * 64 + x] & 255));
		results_line("  %s: %d kept texels changed", kModeName[m], wrong);
		bad += wrong != 0;
		bad += expect("new", m, &g_t[m].tex, 54, 54, 200);
		vgxRenderTargetSetClear(g_t[m].rt, VGX_CLEAR_ALL, 0x000000FF, 1.0f);
	}
	return bad;
}

/* Sizes that don't fill whole tiles, with memory on both sides that must
 * stay as it was, and depth used up to the last corner. */
static int test_sizes(void)
{
	static const struct { unsigned int w, h; } k[] = { { 100, 50 }, { 33, 17 }, { 8, 8 }, { 480, 272 }, { 960, 544 } };
	enum { SIDE = 1024 };
	int bad = 0;
	for (int i = 0; i < 5; i++)
		for (int m = 1; m < 3; m++) {
			int w = (int)k[i].w, h = (int)k[i].h, hit = 0, wrong = 0;
			Target t;
			uint8_t *side[4];
			side[0] = vgxAlloc(VGX_MEM_VRAM, SIDE);
			side[1] = vgxAlloc(VGX_MEM_RAM, SIDE);
			int err = target_make(&t, k[i].w, k[i].h, RGBA8, VGX_TARGET_DEPTH | kModeFlag[m]);
			side[2] = vgxAlloc(VGX_MEM_VRAM, SIDE);
			side[3] = vgxAlloc(VGX_MEM_RAM, SIDE);
			for (int s = 0; s < 4; s++)
				if (side[s])
					memset(side[s], 0x5A, SIDE);
			if (err >= 0) {
				const float fw = (float)w, fh = (float)h;
				const float nearer[12] = { 0, 0, -0.5f, fw, 0, -0.5f, 0, fh, -0.5f, fw, fh, -0.5f };
				const float farther[12] = { 0, 0, 0.5f, fw, 0, 0.5f, 0, fh, 0.5f, fw, fh, 0.5f };
				vgxFrameBegin();
				draw_on(t.rt);
				strip(nearer, 4, kDim);
				strip(farther, 4, kGreen);
				frame_show();
				for (int y = 0; y < h; y++)
					for (int x = 0; x < w; x++)
						wrong += texel32(&t.tex, x, y) != 0xFFC8C8C8u;
			}
			for (int s = 0; s < 4; s++)
				for (int b = 0; side[s] && b < SIDE; b++)
					hit += side[s][b] != 0x5A;
			results_line("  %dx%d %s: 0x%08X, %d texels wrong, %d bytes beside it changed", w, h, kModeName[m],
				(unsigned int)err, wrong, hit);
			bad += err < 0 || wrong || hit;
			target_free(&t);
			for (int s = 0; s < 4; s++)
				vgxFree(side[s]);
		}
	return bad;
}

static int test_565(void)
{
	int bad = 0;
	for (int m = 1; m < 3; m++) {
		Target t;
		if (target_make(&t, 64, 32, SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB, kModeFlag[m]) < 0)
			return bad + 1;
		vgxFrameBegin();
		draw_on(t.rt);
		rect(10.5f, 0, 64, 32, kWhite);
		frame_show();
		const uint16_t *row = (const uint16_t *)((const uint8_t *)t.tex.data + 16 * t.tex.stride);
		int g = row[10] >> 5 & 63, r = row[10] >> 11, b = row[10] & 31;
		results_line("  %s: before %04X, half covered %04X, inside %04X", kModeName[m], row[9], row[10], row[11]);
		bad += row[9] != 0 || row[11] != 0xFFFF || g < 30 || g > 33 || r < 14 || r > 17 || b < 14 || b > 17;
		target_free(&t);
	}
	return bad;
}

/* Sprites and text at whole pixels look the same with MSAA. */
static int test_sprites(void)
{
	static uint32_t px[32 * 32];
	vgxTexture noise;
	int bad = 0;
	for (int i = 0; i < 32 * 32; i++)
		px[i] = 0xFF000000u | (uint32_t)i * 40503u;
	if (vgxTextureInit(&noise, 32, 32, RGBA8, VGX_TEX_LINEAR, VGX_MEM_VRAM) < 0)
		return 1;
	vgxTextureUpload(&noise, px, 0);
	vgxFrameBegin();
	for (int m = 0; m < 3; m++) {
		draw_on(g_t[m].rt);
		vgx2dSetBlendMode(VGX_BLEND_ALPHA);
		vgx2dDrawTexture(&noise, 3, 2, VGX2D_WHITE);
		vgx2dDrawText(NULL, 4, 40, 1.0f, VGX2D_WHITE, "vgx 4X!");
	}
	frame_show();
	for (int m = 0; m < 3; m++) {
		int wrong = 0, text = 0;
		for (int y = 0; y < 32; y++)
			for (int x = 0; x < 32; x++)
				wrong += texel32(&g_t[m].tex, x + 3, y + 2) != px[y * 32 + x];
		for (int y = 40; y < 56; y++)
			for (int x = 0; x < 64; x++)
				text += texel32(&g_t[m].tex, x, y) != texel32(&g_t[0].tex, x, y);
		results_line("  %s: %d sprite texels wrong, %d text texels unlike no MSAA", kModeName[m], wrong, text);
		bad += wrong || text;
	}
	vgxTextureFree(&noise);
	return bad;
}

/* Scissor and viewport count the target's pixels, not samples. */
static int test_clip(void)
{
	int bad = 0;
	for (int m = 0; m < 3; m++) {
		Target t;
		int wrong = 0;
		if (target_make(&t, 160, 128, RGBA8, kModeFlag[m]) < 0)
			return bad + 1;
		vgxFrameBegin();
		draw_on(t.rt);
		vgxSetScissor(1, 32, 64, 64, 32);
		rect(0, 0, 160, 128, kWhite);
		vgxSetScissor(0, 0, 0, 0, 0);
		vgxSetViewport(110, 10, 40, 32);
		rect(0, 0, 160, 128, kWhite);
		frame_show();
		for (int y = 0; y < 128; y++)
			for (int x = 0; x < 160; x++) {
				int in = (x >= 32 && x < 96 && y >= 64 && y < 96) || (x >= 110 && x < 150 && y >= 10 && y < 42);
				wrong += channel(&t.tex, x, y, 0) != (in ? 255 : 0);
			}
		results_line("  %s: %d texels wrong", kModeName[m], wrong);
		bad += wrong != 0;
		target_free(&t);
	}
	return bad;
}

static int test_refused(void)
{
	vgxRenderTarget *rt = NULL;
	int both = vgxRenderTargetCreateFromTexture(&rt, &g_t[0].tex, VGX_TARGET_MSAA_2X | VGX_TARGET_MSAA_4X);
	results_line("  2X and 4X together %d (want -1)", both);
	/* For the log: the largest targets GXM makes in each mode. */
	static const unsigned int size[4] = { 1024, 2048, 3072, 4096 };
	for (int m = 0; m < 3; m++) {
		int err[4];
		for (int i = 0; i < 4; i++) {
			vgxTexture tex;
			err[i] = vgxTextureInit(&tex, size[i], 64, RGBA8, VGX_TEX_LINEAR, VGX_MEM_VRAM);
			if (err[i] < 0)
				continue;
			vgxRenderTarget *big = NULL;
			err[i] = vgxRenderTargetCreateFromTexture(&big, &tex, kModeFlag[m]);
			if (err[i] >= 0)
				vgxRenderTargetDelete(big);
			vgxTextureFree(&tex);
		}
		results_line("  %s, 64 high, 1024 to 4096 wide: 0x%08X 0x%08X 0x%08X 0x%08X", kModeName[m],
			(unsigned int)err[0], (unsigned int)err[1], (unsigned int)err[2], (unsigned int)err[3]);
	}
	return both != -1 || rt != NULL;
}

/* Time only, no right or wrong: 960x544 with depth, cleared, and with four
 * see-through layers. */
static int test_speed(void)
{
	int bad = 0;
	for (int m = 0; m < 3; m++) {
		Target t;
		unsigned int us[2];
		if (target_make(&t, 960, 544, RGBA8, VGX_TARGET_DEPTH | kModeFlag[m]) < 0)
			return 1;
		for (int layers = 0; layers < 2; layers++) {
#ifdef __vita__
			enum { FRAMES = 60 };
#else
			enum { FRAMES = 1 }; /* tests/host: the time means nothing there */
#endif
			SceUInt64 t0 = 0;
			for (int f = -1; f < FRAMES; f++) {
				if (f == 0) /* after one frame to warm up */
					t0 = sceKernelGetProcessTimeWide();
				vgxFrameBegin();
				draw_on(t.rt);
				vgxSetBlendMode(VGX_BLEND_ALPHA);
				for (int l = 0; l < layers * 4; l++)
					rect(0, 0, 960, 544, kHalf);
				vgxFrameEnd();
				vgxFinish();
			}
			us[layers] = (unsigned int)((sceKernelGetProcessTimeWide() - t0) / FRAMES);
		}
		results_line("  %s: cleared %u us, with 4 blended layers %u us", kModeName[m], us[0], us[1]);
		bad += !is_close(channel(&t.tex, 959, 543, 0), 239);
		target_free(&t);
	}
	return bad;
}

static const struct { const char *name; int (*run)(void); } kTests[] = {
	{ "SCREEN 2X", test_screen2 },     /* the only one with the screen at 2X */
	{ "SCREEN 4X", test_screen4 },
	{ "EDGES", test_edges },
	{ "HALF PIXELS", test_halves },
	{ "DEPTH", test_depth },
	{ "STENCIL", test_stencil },
	{ "BLENDING", test_blend },
	{ "KEEP", test_keep },
	{ "SIZES", test_sizes },
	{ "RGB565", test_565 },
	{ "SPRITES", test_sprites },
	{ "SCISSOR, VIEWPORT", test_clip },
	{ "REFUSED", test_refused },
	{ "SPEED", test_speed },
};
#define TEST_COUNT ((int)(sizeof(kTests) / sizeof(kTests[0])))

/* ---- main ----------------------------------------------------------------- */

static void shut_down(void)
{
	vgxFinish();
	vgx2dFini();
	for (int m = 0; m < 3; m++)
		target_free(&g_t[m]);
	vgxProgramFini(&g_color);
	vgxFini();
}

static int start_up(SceGxmMultisampleMode screen)
{
	vgxInitParams p;
	vgxInitParamsDefault(&p);
	p.noSplash = 1; /* test pack: no start-up splash */
	p.multisample = screen;
	int err = vgxInit(&p);
	results_line("vgxInit, screen %s: 0x%08X", kModeName[screen], (unsigned int)err);
	if (err < 0)
		return err;
	err = vgx2dInit();
	if (err >= 0) {
		vgxVertexLayout l;
		vgxVertexLayoutInit(&l);
		vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(Vertex, x));
		vgxVertexLayoutAdd(&l, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, offsetof(Vertex, c));
		vgxVertexLayoutSetStride(&l, 0, sizeof(Vertex));
		err = vgxProgramInit(&g_color, (const SceGxmProgram *)color_v_gxp,
			(const SceGxmProgram *)color_f_gxp, &l);
	}
	for (int m = 0; m < 3 && err >= 0; m++)
		err = target_make(&g_t[m], 64, 64, RGBA8, VGX_TARGET_DEPTH | kModeFlag[m]);
	if (err < 0) {
		results_line("setup: 0x%08X", (unsigned int)err);
		shut_down();
		return err;
	}
	vgxRenderTargetSetClear(vgxGetScreen(), VGX_CLEAR_ALL, 0x000000FF, 1.0f);
	return 0;
}

static void result_screen(const int *bad, int failed)
{
	shapes_draw();
	vgxFrameBegin();
	draw_on(vgxGetScreen());
	vgx2dSetBlendMode(VGX_BLEND_ALPHA);
	vgx2dDrawTextf(NULL, 32, 16, 1.0f, VGX2D_WHITE, "VGX MSAA TESTS  %d PASS  %d FAIL",
		TEST_COUNT - failed, failed);
	for (int i = 0; i < TEST_COUNT; i++)
		vgx2dDrawTextf(NULL, 32, 48 + (float)i * 24, 1.0f,
			bad[i] ? VGX2D_RGBA(255, 80, 70, 255) : VGX2D_RGBA(80, 230, 100, 255),
			"%d %s: %s", i + 1, kTests[i].name, bad[i] ? "FAIL" : "PASS");
	for (int m = 0; m < 3; m++) {
		float x = 320 + (float)m * 208;
		vgx2dDrawText(NULL, x, 48, 1.0f, VGX2D_WHITE, kModeName[m]);
		vgx2dDrawTexturePart(&g_t[m].tex, 0, 0, 64, 64, x, 72, 192, 192, VGX2D_WHITE);
	}
	vgx2dDrawText(NULL, 320, 296, 1.0f, VGX2D_WHITE, "the screen itself (4X)");
	draw_on(vgxGetScreen());
	draw_shape(320, 320, kWhite);
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
}

int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0;
	int failed = 0, up = 0;
	static int bad[TEST_COUNT];

	sceIoMkdir("ux0:data/vgx", 0777);
	sceIoMkdir(RESULTS_DIR, 0777);
	sceIoRemove(RESULTS_FILE);
	results_line("vgx MSAA tests, %d tests, %s launch", TEST_COUNT, relay ? "relay" : "normal");
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);

	for (int i = 0; i < TEST_COUNT; i++) {
		if (i < 2) {
			if (up)
				shut_down();
			up = start_up(i ? SCE_GXM_MULTISAMPLE_4X : SCE_GXM_MULTISAMPLE_2X) >= 0;
		}
		/* Logged before it runs: if the GPU hangs, this is the last line. */
		results_line("TEST %d %s", i + 1, kTests[i].name);
		bad[i] = up ? kTests[i].run() : 1;
		failed += bad[i] != 0;
		results_line("  %s", bad[i] ? "FAIL" : "PASS");
	}
	if (up)
		result_screen(bad, failed);
	results_line("DONE: %d of %d passed", TEST_COUNT - failed, TEST_COUNT);

	if (relay) {
		if (up)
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

	if (up)
		shut_down();
	vgxTestEnd(failed);
	sceKernelExitProcess(0);
	return 0;
}
