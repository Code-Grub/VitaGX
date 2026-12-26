/*
 * vgx stencil test pack.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Each test draws into its own 128x96 tile, waits for the GPU and checks
 * pixels of the frame. Most write values into the stencil buffer, then
 * show them by drawing with func EQUAL: green where the value is the one
 * expected. Results are written before the next test starts, so a GPU
 * hang still leaves the earlier ones and names the test that hung:
 *   ux0:data/vgx/VGXN00001/results.txt  every launch
 *   ux0:data/vgx/VGXN00001/log.txt      relay runs (see vgx_test.h)
 *
 * At the end the tiles are drawn again in one frame with their results. A
 * normal launch waits for START; a relay run saves "results".
 *
 * Shaders are vita2d's compiled color_v and color_f (MIT, Sergi Granell),
 * used unchanged. The labels use vgx2d.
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

#define TITLEID "VGXN00001"
#define RESULTS_DIR "ux0:data/vgx/" TITLEID
#define RESULTS_FILE RESULTS_DIR "/results.txt"

#define TILE_W 128
#define TILE_H 96
#define TOLERANCE 3       /* per channel, in 1/255 steps */
#define LEAK_FRAMES 120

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

/* ---- drawing --------------------------------------------------------- */

typedef struct { float x, y, z; uint8_t c[4]; } Vertex;

static vgxProgram g_color;
static vgxRenderTarget *g_screen;
static vgxTexture g_offTex, g_noTex;
static vgxRenderTarget *g_off, *g_no;   /* with and without stencil */

static const uint8_t kBg[4]     = { 0x20, 0x20, 0x28, 255 };
static const uint8_t kGray[4]   = { 100, 100, 100, 255 };
static const uint8_t kRed[4]    = { 220, 40, 40, 255 };
static const uint8_t kGreen[4]  = { 40, 200, 70, 255 };
static const uint8_t kBlue[4]   = { 40, 80, 240, 255 };
static const uint8_t kYellow[4] = { 240, 220, 40, 255 };
static const uint8_t kPurple[4] = { 90, 20, 120, 255 };

static uint32_t rgba32(const uint8_t c[4])
{
	return ((uint32_t)c[0] << 24) | ((uint32_t)c[1] << 16) | ((uint32_t)c[2] << 8) | c[3];
}

#define F(name)  SCE_GXM_STENCIL_FUNC_##name
#define OP(name) SCE_GXM_STENCIL_OP_##name

static void stencil_defaults(void)
{
	vgxSetStencilTest(0);
	vgxSetStencilFunc(VGX_FACE_BOTH, F(ALWAYS), 0, 0xFF, 0xFF);
	vgxSetStencilOp(VGX_FACE_BOTH, OP(KEEP), OP(KEEP), OP(KEEP));
}

/* vgxFrameDrawOn, default state, and pixel coordinates (y down). */
static void draw_on(vgxRenderTarget *rt)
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
}

static void draw_state(void)
{
	vgxSetBlendMode(VGX_BLEND_NONE);
	vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS); /* on in tests 6 and 8 */
	vgxSetDepthWrite(1);
	vgxSetCullMode(VGX_CULL_NONE);
	stencil_defaults();
}

/* A rectangle as two triangles, counter-clockwise on screen (front) or
 * clockwise (back). z is -1 (near) to 1 (far). */
static void quad_face(float x, float y, float w, float h, float z, const uint8_t c[4], int back)
{
	Vertex *v = vgxFrameAlloc(6 * sizeof(Vertex), 16);
	if (!v)
		return;
	/* top left, bottom left, top right, bottom right */
	const float px[4] = { x, x, x + w, x + w }, py[4] = { y, y + h, y, y + h };
	static const uint8_t front[6] = { 0, 1, 2, 2, 1, 3 }, clockwise[6] = { 0, 2, 1, 2, 3, 1 };
	for (int i = 0; i < 6; i++) {
		int k = back ? clockwise[i] : front[i];
		v[i].x = px[k];
		v[i].y = py[k];
		v[i].z = z;
		memcpy(v[i].c, c, 4);
	}
	vgxBindProgram(&g_color);
	vgxBindVertexBuffer(0, v);
	int err = vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 6);
	if (err < 0)
		results_line("  draw: 0x%08X", (unsigned int)err);
}

static void quad(float x, float y, float w, float h, const uint8_t c[4])
{
	quad_face(x, y, w, h, 0, c, 0);
}

/* Store v in the stencil buffer under the rectangle (and draw it in c). */
static void store(float x, float y, float w, float h, unsigned int v, const uint8_t c[4])
{
	vgxSetStencilTest(1);
	vgxSetStencilFunc(VGX_FACE_BOTH, F(ALWAYS), v, 0xFF, 0xFF);
	vgxSetStencilOp(VGX_FACE_BOTH, OP(KEEP), OP(KEEP), OP(REPLACE));
	quad(x, y, w, h, c);
}

/* Draw the rectangle in c where the stencil buffer holds v. */
static void show(float x, float y, float w, float h, unsigned int v, const uint8_t c[4])
{
	vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
	vgxSetStencilTest(1);
	vgxSetStencilFunc(VGX_FACE_BOTH, F(EQUAL), v, 0xFF, 0xFF);
	vgxSetStencilOp(VGX_FACE_BOTH, OP(KEEP), OP(KEEP), OP(KEEP));
	quad(x, y, w, h, c);
}

/* ---- tests ------------------------------------------------------------ */

typedef struct Test Test;
struct Test {
	const char *name;                 /* shown on screen */
	const char *what;                 /* one line for the log */
	void (*offscreen)(Test *t);       /* before the screen's scene, or NULL */
	void (*draw)(Test *t);            /* in it, state at its defaults */
	void (*check)(Test *t);           /* pixel checks */
	void (*run)(Test *t);             /* instead of all three: own frames */
	float x, y;
	int ran, bad;
	char note[24];
};

static int close_to(const uint8_t *got, const uint8_t *want)
{
	for (int c = 0; c < 4; c++) {
		int d = (int)got[c] - (int)want[c];
		if (d < -TOLERANCE || d > TOLERANCE)
			return 0;
	}
	return 1;
}

static void compare(Test *t, const uint8_t *got, const uint8_t *want, const char *what, int i)
{
	if (close_to(got, want))
		return;
	if (++t->bad <= 10)
		results_line("  %s %d: got %02X%02X%02X%02X want %02X%02X%02X%02X", what, i,
			got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
}

/* Pixel (dx, dy) of the tile in the last frame. */
static const uint8_t *pixel(Test *t, int dx, int dy)
{
	static const uint8_t none[4];
	void *data;
	unsigned int w, h, stride;
	if (vgxTestGetLastFrame(&data, &w, &h, &stride) < 0)
		return none;
	return (const uint8_t *)data + (((size_t)t->y + (size_t)dy) * stride + (size_t)t->x + (size_t)dx) * 4;
}

static void expect(Test *t, int dx, int dy, const uint8_t want[4], const char *what, int i)
{
	compare(t, pixel(t, dx, dy), want, what, i);
}

/* 1: a mask shape, then a full tile drawn only where the mask is. */
static void mask_draw(Test *t)
{
	quad(t->x, t->y, TILE_W, TILE_H, kGray);
	store(t->x + 32, t->y + 24, 64, 48, 1, kBlue);
	show(t->x, t->y, TILE_W, TILE_H, 1, kGreen);
}

static void mask_check(Test *t)
{
	expect(t, 64, 48, kGreen, "inside", 0);
	expect(t, 33, 25, kGreen, "inside corner", 0);
	expect(t, 94, 70, kGreen, "inside corner", 1);
	expect(t, 16, 48, kGray, "outside", 0);
	expect(t, 112, 48, kGray, "outside", 1);
	expect(t, 64, 12, kGray, "outside", 2);
	expect(t, 64, 84, kGray, "outside", 3);
	expect(t, 30, 48, kGray, "outside edge", 0);
	expect(t, 97, 48, kGray, "outside edge", 1);
}

/* 2: with the test off, draws pass and leave the stored values alone. */
static void off_draw(Test *t)
{
	store(t->x, t->y, 64, TILE_H, 1, kGray);
	vgxSetStencilFunc(VGX_FACE_BOTH, F(NEVER), 9, 0xFF, 0xFF);
	vgxSetStencilOp(VGX_FACE_BOTH, OP(REPLACE), OP(REPLACE), OP(REPLACE));
	vgxSetStencilTest(0);
	quad(t->x, t->y, TILE_W, TILE_H, kYellow);
	show(t->x, t->y, TILE_W, TILE_H, 1, kGreen);
}

static void off_check(Test *t)
{
	expect(t, 32, 48, kGreen, "stored 1", 0);
	expect(t, 96, 48, kYellow, "stored 0", 0);
}

/* 3: writeMask limits the bits stored, compareMask the bits compared. */
static void masks_draw(Test *t)
{
	quad(t->x, t->y, TILE_W, TILE_H, kRed);
	vgxSetStencilTest(1);
	vgxSetStencilOp(VGX_FACE_BOTH, OP(KEEP), OP(KEEP), OP(REPLACE));
	vgxSetStencilFunc(VGX_FACE_BOTH, F(ALWAYS), 0xFF, 0xFF, 0x0F);  /* stores 0F */
	quad(t->x, t->y, 64, TILE_H, kRed);
	store(t->x + 64, t->y, 64, TILE_H, 0x35, kRed);
	show(t->x, t->y, TILE_W, TILE_H, 0x0F, kGreen);
	vgxSetStencilFunc(VGX_FACE_BOTH, F(EQUAL), 0xF5, 0x0F, 0xFF);   /* 5 = 5 */
	quad(t->x, t->y, TILE_W, TILE_H, kBlue);
}

static void masks_check(Test *t)
{
	expect(t, 32, 48, kGreen, "write mask", 0);
	expect(t, 96, 48, kBlue, "compare mask", 0);
}

/* 4: each operation, one 16 px column each. */
static const struct { SceGxmStencilOp op; uint8_t from, to; } kOps[8] = {
	{ OP(INCR), 5, 6 }, { OP(DECR), 5, 4 }, { OP(INVERT), 5, 0xFA }, { OP(ZERO), 5, 0 },
	{ OP(INCR), 255, 255 }, { OP(INCR_WRAP), 255, 0 },
	{ OP(DECR), 0, 0 }, { OP(DECR_WRAP), 0, 255 },
};

static void ops_draw(Test *t)
{
	for (int i = 0; i < 8; i++) {
		float x = t->x + (float)i * 16;
		store(x, t->y, 16, TILE_H, kOps[i].from, kRed);
		vgxSetStencilOp(VGX_FACE_BOTH, OP(KEEP), OP(KEEP), kOps[i].op);
		quad(x, t->y, 16, TILE_H, kRed);
		show(x, t->y, 16, TILE_H, kOps[i].to, kGreen);
	}
}

static void ops_check(Test *t)
{
	for (int i = 0; i < 8; i++)
		expect(t, i * 16 + 8, 48, kGreen, "op column", i);
}

/* 5: each function against stored 5, ref 4, 5 and 6 from top to bottom. */
static const struct { SceGxmStencilFunc func; uint8_t pass[3]; } kFuncs[8] = {
	{ F(NEVER), { 0, 0, 0 } }, { F(LESS), { 1, 0, 0 } }, { F(EQUAL), { 0, 1, 0 } },
	{ F(LESS_EQUAL), { 1, 1, 0 } }, { F(GREATER), { 0, 0, 1 } }, { F(NOT_EQUAL), { 1, 0, 1 } },
	{ F(GREATER_EQUAL), { 0, 1, 1 } }, { F(ALWAYS), { 1, 1, 1 } },
};

static void funcs_draw(Test *t)
{
	store(t->x, t->y, TILE_W, TILE_H, 5, kGray);
	vgxSetStencilOp(VGX_FACE_BOTH, OP(KEEP), OP(KEEP), OP(KEEP));
	for (int i = 0; i < 8; i++)
		for (int r = 0; r < 3; r++) {
			vgxSetStencilFunc(VGX_FACE_BOTH, kFuncs[i].func, 4 + (unsigned int)r, 0xFF, 0xFF);
			quad(t->x + (float)i * 16, t->y + (float)r * 32, 16, 32, kGreen);
		}
}

static void funcs_check(Test *t)
{
	for (int i = 0; i < 8; i++)
		for (int r = 0; r < 3; r++)
			expect(t, i * 16 + 8, r * 32 + 16, kFuncs[i].pass[r] ? kGreen : kGray,
				"func column * 10 + row", i * 10 + r);
}

/* 6: the stencil-fail and depth-fail operations. The left half has
 * something nearer; the bottom half then fails the stencil test. */
static void fail_draw(Test *t)
{
	vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
	quad_face(t->x, t->y, TILE_W, TILE_H, 0.9f, kGray, 0);
	quad_face(t->x, t->y, 64, TILE_H, -0.5f, kGray, 0);
	vgxSetStencilTest(1);
	vgxSetStencilOp(VGX_FACE_BOTH, OP(KEEP), OP(INCR), OP(KEEP));
	quad_face(t->x, t->y, TILE_W, TILE_H, 0.5f, kYellow, 0);
	vgxSetStencilFunc(VGX_FACE_BOTH, F(NEVER), 9, 0xFF, 0xFF);
	vgxSetStencilOp(VGX_FACE_BOTH, OP(REPLACE), OP(KEEP), OP(KEEP));
	quad(t->x, t->y + 48, TILE_W, 48, kRed);
	show(t->x, t->y, TILE_W, TILE_H, 1, kGreen);
	show(t->x, t->y, TILE_W, TILE_H, 9, kBlue);
}

static void fail_check(Test *t)
{
	expect(t, 32, 24, kGreen, "depth fail", 0);
	expect(t, 96, 24, kYellow, "depth pass", 0);
	expect(t, 32, 72, kBlue, "stencil fail", 0);
	expect(t, 96, 72, kBlue, "stencil fail", 1);
}

/* 7: front (left) and back (right) faces with their own state. */
static void faces_draw(Test *t)
{
	quad(t->x, t->y, TILE_W, TILE_H, kRed);
	vgxSetStencilTest(1);
	vgxSetStencilFunc(VGX_FACE_FRONT, F(ALWAYS), 1, 0xFF, 0xFF);
	vgxSetStencilFunc(VGX_FACE_BACK, F(ALWAYS), 2, 0xFF, 0xFF);
	vgxSetStencilOp(VGX_FACE_BOTH, OP(KEEP), OP(KEEP), OP(REPLACE));
	quad_face(t->x, t->y, 64, TILE_H, 0, kRed, 0);
	quad_face(t->x + 64, t->y, 64, TILE_H, 0, kRed, 1);
	show(t->x, t->y, TILE_W, TILE_H, 1, kGreen);
	show(t->x, t->y, TILE_W, TILE_H, 2, kBlue);
}

static void faces_check(Test *t)
{
	expect(t, 32, 48, kGreen, "front", 0);
	expect(t, 96, 48, kBlue, "back", 0);
	if (close_to(pixel(t, 32, 48), kBlue) && close_to(pixel(t, 96, 48), kGreen))
		sceClibSnprintf(t->note, sizeof(t->note), "FACES SWAPPED");
	else if (close_to(pixel(t, 32, 48), kGreen) && close_to(pixel(t, 96, 48), kGreen))
		sceClibSnprintf(t->note, sizeof(t->note), "BACK STATE IGNORED");
}

/* 8: while the faces differ, the depth test still works on both. The top
 * half has something nearer; back faces count their depth fails. */
static void face_depth_draw(Test *t)
{
	vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
	quad_face(t->x, t->y, TILE_W, TILE_H, 0.9f, kRed, 0);
	quad_face(t->x, t->y, TILE_W, 48, -0.5f, kGray, 0);
	vgxSetStencilTest(1);
	vgxSetStencilOp(VGX_FACE_BACK, OP(KEEP), OP(INCR), OP(KEEP));
	quad_face(t->x, t->y, 64, TILE_H, 0.5f, kYellow, 0);
	quad_face(t->x + 64, t->y, 64, TILE_H, 0.5f, kYellow, 1);
	/* Farther than those, so hidden if both wrote their depth. */
	quad_face(t->x, t->y, 64, TILE_H, 0.7f, kRed, 0);
	vgxSetStencilOp(VGX_FACE_BACK, OP(KEEP), OP(KEEP), OP(KEEP));
	quad_face(t->x + 64, t->y, 64, TILE_H, 0.7f, kRed, 1);
	show(t->x, t->y, TILE_W, TILE_H, 1, kGreen);
}

static void face_depth_check(Test *t)
{
	expect(t, 32, 24, kGray, "front hidden", 0);
	expect(t, 96, 24, kGreen, "back hidden", 0);
	expect(t, 32, 72, kYellow, "front visible", 0);
	expect(t, 96, 72, kYellow, "back visible", 0);
}

/* 9: a stencil test left on must not stop the next frame's clear, nor may
 * the clear write the stencil buffer. */
static void clear_run(Test *t)
{
	vgxFrameBegin();
	draw_on(g_screen);
	draw_state();
	vgxSetStencilTest(1);
	vgxSetStencilFunc(VGX_FACE_BOTH, F(EQUAL), 1, 0xFF, 0xFF);
	vgxSetStencilOp(VGX_FACE_BOTH, OP(REPLACE), OP(REPLACE), OP(REPLACE));
	vgxFrameEnd();
	vgxTestFrame();

	vgxRenderTargetSetClear(g_screen, VGX_CLEAR_ALL, rgba32(kPurple), 1.0f);
	vgxFrameBegin();
	draw_on(g_screen);
	show(t->x, t->y, 64, TILE_H, 0, kGreen);
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
	vgxRenderTargetSetClear(g_screen, VGX_CLEAR_ALL, rgba32(kBg), 1.0f);
	expect(t, 96, 48, kPurple, "cleared", 0);
	expect(t, 32, 48, kGreen, "stencil 0", 0);
}

/* 10: values written in one frame are gone in the next, over 120 frames. */
static void leak_run(Test *t)
{
	int leaks = 0, notZero = 0;
	for (int f = 0; f < LEAK_FRAMES; f++) {
		vgxFrameBegin();
		draw_on(g_screen);
		draw_state();
		quad(t->x, t->y, TILE_W, TILE_H, kGray);
		if (f & 1) {
			show(t->x, t->y, TILE_W, TILE_H, 1, kRed);
			show(t->x, t->y, TILE_W, TILE_H, 0, kGreen);
		} else {
			store(t->x + 32, t->y + 24, 64, 48, 1, kBlue);
		}
		vgxFrameEnd();
		vgxTestFrame();
		if (!(f & 1))
			continue;
		vgxFinish();
		leaks += close_to(pixel(t, 64, 48), kRed);
		notZero += !close_to(pixel(t, 64, 48), kGreen) || !close_to(pixel(t, 16, 48), kGreen);
	}
	results_line("  %d of %d checked frames kept the mask, %d not all 0", leaks, LEAK_FRAMES / 2, notZero);
	t->bad += notZero;
	if (leaks)
		sceClibSnprintf(t->note, sizeof(t->note), "LEAKED %d", leaks);
}

/* 11: stencil on an offscreen target, and the screen's own is separate. */
static void off_target(Test *t)
{
	draw_on(g_off);
	draw_state();
	quad(0, 0, 64, 64, kGray);
	store(16, 16, 32, 32, 1, kBlue);
	show(0, 0, 64, 64, 1, kGreen);
}

static void texture_tile(Test *t, vgxTexture *tex)
{
	stencil_defaults();
	vgx2dDrawTexture(tex, t->x + 32, t->y + 16, VGX2D_WHITE);
}

static void off_target_draw(Test *t)
{
	texture_tile(t, &g_offTex);
	show(t->x, t->y, 16, TILE_H, 0, kGreen);
}

static const uint8_t *texel(const vgxTexture *tex, int x, int y)
{
	return (const uint8_t *)tex->data + (size_t)y * tex->stride + (size_t)x * 4;
}

static void off_target_check(Test *t)
{
	compare(t, texel(&g_offTex, 32, 32), kGreen, "texel inside", 0);
	compare(t, texel(&g_offTex, 8, 32), kGray, "texel outside", 0);
	compare(t, texel(&g_offTex, 56, 56), kGray, "texel outside", 1);
	expect(t, 64, 48, kGreen, "screen inside", 0);
	expect(t, 8, 48, kGreen, "screen's own stencil", 0);
}

/* 12: a target without a stencil buffer ignores the state. */
static void no_target(Test *t)
{
	draw_on(g_no);
	draw_state();
	vgxSetStencilTest(1);
	vgxSetStencilFunc(VGX_FACE_BOTH, F(NEVER), 1, 0xFF, 0xFF);
	quad(0, 0, 64, 64, kGreen);
}

static void no_target_draw(Test *t)
{
	texture_tile(t, &g_noTex);
}

static void no_target_check(Test *t)
{
	compare(t, texel(&g_noTex, 32, 32), kGreen, "texel", 0);
	expect(t, 64, 48, kGreen, "screen", 0);
}

/* 13: vgx2d draws go through the stencil test. */
static void two_d_draw(Test *t)
{
	quad(t->x, t->y, TILE_W, TILE_H, kGray);
	store(t->x + 32, t->y + 24, 64, 48, 1, kBlue);
	vgxSetStencilFunc(VGX_FACE_BOTH, F(EQUAL), 1, 0xFF, 0xFF);
	vgxSetStencilOp(VGX_FACE_BOTH, OP(KEEP), OP(KEEP), OP(KEEP));
	vgx2dDrawRect(t->x, t->y, TILE_W, TILE_H, rgba32(kGreen));
	/* Queued before this call, so drawn with the state above. */
	stencil_defaults();
}

static void two_d_check(Test *t)
{
	expect(t, 64, 48, kGreen, "inside", 0);
	expect(t, 16, 48, kGray, "outside", 0);
	expect(t, 64, 12, kGray, "outside", 1);
}

static Test kTests[] = {
	{ "MASK", "mask written with REPLACE, tile drawn with EQUAL", NULL, mask_draw, mask_check, NULL },
	{ "TEST OFF", "draws with the test off pass and store nothing", NULL, off_draw, off_check, NULL },
	{ "MASKS", "write mask and compare mask", NULL, masks_draw, masks_check, NULL },
	{ "OPS", "INCR DECR INVERT ZERO, INCR and DECR at the ends, clamped and wrapped", NULL, ops_draw, ops_check, NULL },
	{ "FUNCS", "all 8 functions, ref 4 5 6 against stored 5", NULL, funcs_draw, funcs_check, NULL },
	{ "FAIL OPS", "stencil fail and depth fail operations", NULL, fail_draw, fail_check, NULL },
	{ "FACES", "front and back faces store different values", NULL, faces_draw, faces_check, NULL },
	{ "FACE DEPTH", "depth test and write on both faces while they differ", NULL, face_depth_draw, face_depth_check, NULL },
	{ "CLEAR", "clear after a frame that left the stencil test on", NULL, NULL, NULL, clear_run },
	{ "NO LEAK", "stencil back to 0 every frame, 120 frames", NULL, NULL, NULL, leak_run },
	{ "OFFSCREEN", "stencil on a texture target", off_target, off_target_draw, off_target_check, NULL },
	{ "NO STENCIL", "target without a stencil buffer ignores the state", no_target, no_target_draw, no_target_check, NULL },
	{ "2D MASK", "vgx2d rectangle through a mask", NULL, two_d_draw, two_d_check, NULL },
};
#define TEST_COUNT ((int)(sizeof(kTests) / sizeof(kTests[0])))

/* ---- running ------------------------------------------------------------ */

static int make_target(vgxTexture *tex, vgxRenderTarget **rt, unsigned int flags)
{
	int err = vgxTextureInit(tex, 64, 64, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR,
		VGX_TEX_LINEAR, VGX_MEM_VRAM);
	if (err < 0)
		return err;
	return vgxRenderTargetCreateFromTexture(rt, tex, flags);
}

static int setup(void)
{
	vgxVertexLayout l;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(Vertex, x));
	vgxVertexLayoutAdd(&l, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, offsetof(Vertex, c));
	vgxVertexLayoutSetStride(&l, 0, sizeof(Vertex));
	int err = vgxProgramInit(&g_color, (const SceGxmProgram *)color_v_gxp,
		(const SceGxmProgram *)color_f_gxp, &l);
	results_line("color program: 0x%08X", (unsigned int)err);
	if (err < 0)
		return err;
	err = make_target(&g_offTex, &g_off, VGX_TARGET_DEPTH);
	results_line("target with stencil: 0x%08X", (unsigned int)err);
	if (err < 0)
		return err;
	err = make_target(&g_noTex, &g_no, 0);
	results_line("target without: 0x%08X", (unsigned int)err);
	return err;
}

static void run_test(Test *t)
{
	if (t->run) {
		t->run(t);
		return;
	}
	vgxFrameBegin();
	if (t->offscreen)
		t->offscreen(t);
	draw_on(g_screen);
	draw_state();
	t->draw(t);
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
	t->check(t);
}

static void result_screen(int failed)
{
	char line[48];
	vgxFrameBegin();
	for (int i = 0; i < TEST_COUNT; i++)
		if (kTests[i].offscreen)
			kTests[i].offscreen(&kTests[i]);
	draw_on(g_screen);
	for (int i = 0; i < TEST_COUNT; i++) {
		draw_state();
		if (kTests[i].draw)
			kTests[i].draw(&kTests[i]);
		else
			quad(kTests[i].x, kTests[i].y, TILE_W, TILE_H, kTests[i].bad ? kRed : kGreen);
	}
	stencil_defaults();
	sceClibSnprintf(line, sizeof(line), "VGX STENCIL TESTS  %d PASS  %d FAIL", TEST_COUNT - failed, failed);
	vgx2dDrawText(NULL, 32, 16, 1.0f, VGX2D_WHITE, line);
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		sceClibSnprintf(line, sizeof(line), "%d %s: %s", i + 1, t->name,
			!t->ran ? "NOT RUN" : t->bad ? "FAIL" : "PASS");
		vgx2dDrawText(NULL, t->x, t->y + TILE_H + 2, 1.0f,
			t->bad ? VGX2D_RGBA(255, 80, 70, 255) : VGX2D_RGBA(80, 230, 100, 255), line);
		if (t->note[0])
			vgx2dDrawText(NULL, t->x, t->y + TILE_H + 18, 1.0f, VGX2D_WHITE, t->note);
	}
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
}

int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0;
	int failed = TEST_COUNT;

	sceIoMkdir("ux0:data/vgx", 0777);
	sceIoMkdir(RESULTS_DIR, 0777);
	sceIoRemove(RESULTS_FILE);
	results_line("vgx stencil tests, %d tests, %s launch", TEST_COUNT, relay ? "relay" : "normal");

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

	g_screen = vgxGetScreen();
	vgxRenderTargetSetClear(g_screen, VGX_CLEAR_ALL, rgba32(kBg), 1.0f);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);
	for (int i = 0; i < TEST_COUNT; i++) {
		kTests[i].x = (float)(32 + (i % 5) * 184);
		kTests[i].y = (float)(48 + (i / 5) * 160);
	}
	if (setup() < 0) {
		results_line("setup failed, no tests run");
		goto fini;
	}

	failed = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		/* Logged before drawing: if the GPU hangs, this is the last line. */
		results_line("TEST %d %s: %s", i + 1, t->name, t->what);
		run_test(t);
		t->ran = 1;
		if (t->bad)
			failed++;
		results_line("  %s%s%s", t->bad ? "FAIL" : "PASS", t->note[0] ? ", " : "", t->note);
	}
	result_screen(failed);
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
	if (g_off)
		vgxRenderTargetDelete(g_off);
	if (g_no)
		vgxRenderTargetDelete(g_no);
	vgxTextureFree(&g_offTex);
	vgxTextureFree(&g_noTex);
	vgxProgramFini(&g_color);
	vgxFini();
exit:
	vgxTestEnd(failed);
	sceKernelExitProcess(0);
	return 0;
}
