/*
 * vgx DXT (compressed) texture test pack.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Fills DXT1, DXT3 and DXT5 textures with random blocks, which use every
 * color mode, index and alpha ramp, draws them with vgx2d and compares
 * every pixel, alpha included, with a decoder written from the formats'
 * definition (below). Results are written before the next test starts:
 *   ux0:data/vgx/VGXU00001/results.txt  every launch
 *   ux0:data/vgx/VGXU00001/log.txt      relay runs (see vgx_test.h)
 *
 * At the end the textures are drawn again in one frame with their results.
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

#define TITLEID "VGXU00001"
#define RESULTS_DIR "ux0:data/vgx/" TITLEID
#define RESULTS_FILE RESULTS_DIR "/results.txt"

#define TOLERANCE 3       /* per channel, in 1/255 steps */
#define MAX_W 128
#define MAX_H 128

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

/* ---- reference decoder ------------------------------------------------- */

typedef enum { DXT1, DXT3, DXT5 } Kind;

static const SceGxmTextureFormat kFormat[3] = {
	SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR, SCE_GXM_TEXTURE_FORMAT_UBC2_ABGR,
	SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR,
};

static unsigned int block_size(Kind k) { return k == DXT1 ? 8 : 16; }

static void color565(unsigned int v, int c[3])
{
	int r = (int)(v >> 11), g = (int)(v >> 5 & 63), b = (int)(v & 31);
	c[0] = r << 3 | r >> 2;
	c[1] = g << 2 | g >> 4;
	c[2] = b << 3 | b >> 2;
}

/* Texel (x, y) of a block, R G B A. */
static void decode(Kind kind, const uint8_t *b, unsigned int x, unsigned int y, int out[4])
{
	unsigned int k = y * 4 + x;
	out[3] = 255;
	if (kind == DXT3) {
		out[3] = (b[k / 2] >> (k & 1) * 4 & 15) * 17;
	} else if (kind == DXT5) {
		uint64_t bits = 0;
		for (int i = 0; i < 6; i++)
			bits |= (uint64_t)b[2 + i] << (8 * i);
		int code = (int)(bits >> 3 * k & 7), a0 = b[0], a1 = b[1];
		if (code < 2)
			out[3] = b[code];
		else if (a0 > a1)
			out[3] = ((8 - code) * a0 + (code - 1) * a1) / 7;
		else if (code < 6)
			out[3] = ((6 - code) * a0 + (code - 1) * a1) / 5;
		else
			out[3] = code == 6 ? 0 : 255;
	}
	if (kind != DXT1)
		b += 8;
	unsigned int v0 = b[0] | (unsigned int)b[1] << 8, v1 = b[2] | (unsigned int)b[3] << 8;
	int c0[3], c1[3], code = b[4 + y] >> x * 2 & 3;
	color565(v0, c0);
	color565(v1, c1);
	int three = kind == DXT1 && v0 <= v1;
	for (int i = 0; i < 3; i++) {
		if (code < 2)
			out[i] = code ? c1[i] : c0[i];
		else if (three)
			out[i] = code == 2 ? (c0[i] + c1[i]) / 2 : 0;
		else
			out[i] = code == 2 ? (2 * c0[i] + c1[i]) / 3 : (c0[i] + 2 * c1[i]) / 3;
	}
	if (three && code == 3)
		out[3] = 0;
}

/* ---- tests ------------------------------------------------------------- */

typedef struct {
	const char *name;             /* shown on screen */
	Kind kind;
	unsigned int w, h;
	vgxMemType mem;
	unsigned int pitchBlocks;     /* extra blocks per source row */
	int zoom;                     /* 2: drawn at 2x with linear filtering */
	int repeat;                   /* 2: drawn 2 x 2 times with REPEAT */
	/* Compare with the same picture as an RGBA8 texture instead of with
	 * the arithmetic: at sizes that aren't powers of two the GPU's filter
	 * weights are a little off for every format (hardware run 37). */
	int control;

	float x, y;
	vgxTexture tex;
	int ran, bad;
} Test;

static Test kTests[] = {
	{ .name = "DXT1", .kind = DXT1, .w = 64, .h = 64 },
	{ .name = "DXT3", .kind = DXT3, .w = 64, .h = 64 },
	{ .name = "DXT5", .kind = DXT5, .w = 64, .h = 64 },
	{ .name = "WIDE", .kind = DXT1, .w = 128, .h = 32 },
	{ .name = "TALL VRAM", .kind = DXT5, .w = 16, .h = 128, .mem = VGX_MEM_VRAM },
	{ .name = "100X52", .kind = DXT1, .w = 100, .h = 52 },
	{ .name = "30X18", .kind = DXT5, .w = 30, .h = 18 },
	{ .name = "4X4", .kind = DXT1, .w = 4, .h = 4 },
	{ .name = "2X1", .kind = DXT3, .w = 2, .h = 1 },
	{ .name = "PITCH", .kind = DXT5, .w = 64, .h = 32, .pitchBlocks = 3 },
	{ .name = "LINEAR", .kind = DXT1, .w = 32, .h = 32, .zoom = 2 },
	{ .name = "LINEAR 30X18", .kind = DXT5, .w = 30, .h = 18, .zoom = 2, .control = 1 },
	{ .name = "REPEAT", .kind = DXT1, .w = 32, .h = 32, .repeat = 2 },
	{ .name = "REPEAT 30X18", .kind = DXT5, .w = 30, .h = 18, .repeat = 2 },
};
#define DRAWN_COUNT ((int)(sizeof(kTests) / sizeof(kTests[0])))
#define TEST_COUNT (DRAWN_COUNT + 1)      /* and the refused calls */

static int g_refusedBad;

static uint8_t g_src[(MAX_W / 4 + 8) * (MAX_H / 4) * 16];
static int g_ref[MAX_H][MAX_W][4];

/* Random blocks for test i, and what they decode to. */
static void make_image(int i, unsigned int *pitch)
{
	Test *t = &kTests[i];
	unsigned int bs = block_size(t->kind);
	uint32_t seed = 1000u + (uint32_t)i;
	*pitch = ((t->w + 3) / 4 + t->pitchBlocks) * bs;
	for (size_t n = 0; n < sizeof(g_src); n++) {
		seed = seed * 1664525u + 1013904223u;
		g_src[n] = (uint8_t)(seed >> 24);
	}
	/* The first block with equal colors, where every index means that color. */
	uint8_t *c = g_src + bs - 8;
	c[2] = c[0];
	c[3] = c[1];
	for (unsigned int y = 0; y < t->h; y++)
		for (unsigned int x = 0; x < t->w; x++)
			decode(t->kind, g_src + y / 4 * *pitch + x / 4 * bs, x & 3, y & 3, g_ref[y][x]);
}

static int setup_texture(int i)
{
	Test *t = &kTests[i];
	unsigned int pitch;
	int err = vgxTextureInit(&t->tex, t->w, t->h, kFormat[t->kind], VGX_TEX_SWIZZLED, t->mem);
	if (err < 0)
		return err;
	make_image(i, &pitch);
	if (t->zoom)
		vgxTextureSetFilter(&t->tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
	if (t->repeat)
		vgxTextureSetWrap(&t->tex, SCE_GXM_TEXTURE_ADDR_REPEAT, SCE_GXM_TEXTURE_ADDR_REPEAT);
	/* 0 where the rows are packed, to test that too. */
	return vgxTextureUpload(&t->tex, g_src, t->pitchBlocks ? pitch : 0);
}

static void draw(const Test *t)
{
	float scale = t->zoom ? (float)t->zoom : 1.0f;
	float n = t->repeat ? (float)t->repeat : 1.0f;
	float x1 = t->x + (float)t->w * scale * n, y1 = t->y + (float)t->h * scale * n;
	const float xy[8] = { t->x, t->y, x1, t->y, x1, y1, t->x, y1 };
	const float uv[8] = { 0, 0, n, 0, n, n, 0, n };
	const uint32_t white[4] = { VGX2D_WHITE, VGX2D_WHITE, VGX2D_WHITE, VGX2D_WHITE };
	vgx2dDrawQuad(&t->tex, xy, uv, white);
}

static int clampi(int v, int n) { return v < 0 ? 0 : v >= n ? n - 1 : v; }

/* What pixel (px, py) of the drawn texture should be. */
static void expected(const Test *t, int px, int py, int out[4])
{
	int w = (int)t->w, h = (int)t->h;
	if (!t->zoom) {
		memcpy(out, g_ref[py % h][px % w], sizeof(int) * 4);
		return;
	}
	/* At 2x a pixel lies a quarter of the way between two texels. */
	int x0 = (px + 1) / 2 - 1, y0 = (py + 1) / 2 - 1;
	int fx = px & 1 ? 1 : 3, fy = py & 1 ? 1 : 3;
	for (int c = 0; c < 4; c++) {
		int s = 0;
		for (int k = 0; k < 4; k++)
			s += g_ref[clampi(y0 + (k >> 1), h)][clampi(x0 + (k & 1), w)][c] *
			     (k & 1 ? fx : 4 - fx) * (k >> 1 ? fy : 4 - fy);
		out[c] = s / 16;
	}
}

static uint8_t g_control[MAX_H * 2][MAX_W * 2][4];

/* Draw test i's picture from an uncompressed texture, in the same place,
 * and keep the pixels. Returns 0 or an error. */
static int draw_control(int i)
{
	static uint8_t rgba[MAX_H][MAX_W][4];
	Test c = kTests[i];
	unsigned int pitch, fw, fh, stride;
	void *data;
	make_image(i, &pitch);
	for (unsigned int y = 0; y < c.h; y++)
		for (unsigned int x = 0; x < c.w; x++)
			for (int k = 0; k < 4; k++)
				rgba[y][x][k] = (uint8_t)g_ref[y][x][k];
	int err = vgxTextureInit(&c.tex, c.w, c.h, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR,
		VGX_TEX_LINEAR, VGX_MEM_RAM);
	if (err < 0)
		return err;
	vgxTextureUpload(&c.tex, rgba, sizeof(rgba[0]));
	vgxTextureSetFilter(&c.tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
	vgxFrameBegin();
	vgxFrameDrawOn(vgxGetScreen());
	vgx2dSetBlendMode(VGX_BLEND_NONE);
	draw(&c);
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
	err = vgxTestGetLastFrame(&data, &fw, &fh, &stride);
	int most = 0;
	for (int y = 0; err >= 0 && y < (int)c.h * 2; y++)
		for (int x = 0; x < (int)c.w * 2; x++) {
			int want[4];
			memcpy(g_control[y][x], (const uint8_t *)data +
				(((size_t)c.y + (size_t)y) * stride + (size_t)c.x + (size_t)x) * 4, 4);
			expected(&c, x, y, want);
			for (int k = 0; k < 4; k++) {
				int d = g_control[y][x][k] - want[k];
				d = d < 0 ? -d : d;
				most = d > most ? d : most;
			}
		}
	results_line("  RGBA8 control: %d from the arithmetic at most", most);
	vgxTextureFree(&c.tex);
	return err;
}

static void check(int i)
{
	Test *t = &kTests[i];
	unsigned int pitch, fw, fh, stride;
	void *data;
	int most = 0;
	make_image(i, &pitch);
	if (vgxTestGetLastFrame(&data, &fw, &fh, &stride) < 0) {
		t->bad = 1;
		return;
	}
	int scale = (t->zoom ? t->zoom : 1) * (t->repeat ? t->repeat : 1);
	for (int y = 0; y < (int)t->h * scale; y++)
		for (int x = 0; x < (int)t->w * scale; x++) {
			const uint8_t *got = (const uint8_t *)data +
				(((size_t)t->y + (size_t)y) * stride + (size_t)t->x + (size_t)x) * 4;
			int want[4], off = 0;
			expected(t, x, y, want);
			if (t->control)
				for (int c = 0; c < 4; c++)
					want[c] = g_control[y][x][c];
			for (int c = 0; c < 4; c++) {
				int d = got[c] > want[c] ? got[c] - want[c] : want[c] - got[c];
				off = d > off ? d : off;
			}
			most = off > most ? off : most;
			if (off > TOLERANCE && ++t->bad <= 6)
				results_line("  (%d,%d): got %02X%02X%02X%02X want %02X%02X%02X%02X", x, y,
					got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
		}
	results_line("  %d pixels wrong, largest difference %d", t->bad, most);
}

/* Calls vgx must refuse, leaving the texture empty. */
static void check_refused(void)
{
	static const struct { SceGxmTextureFormat f; vgxTexLayout l; } k[] = {
		{ SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR, VGX_TEX_LINEAR },
		{ SCE_GXM_TEXTURE_FORMAT_PVRT4BPP_ABGR, VGX_TEX_SWIZZLED },
	};
	for (int i = 0; i < 2; i++) {
		vgxTexture t;
		int err = vgxTextureInit(&t, 64, 64, k[i].f, k[i].l, VGX_MEM_RAM);
		if (err >= 0 || t.data) {
			results_line("  call %d was not refused: 0x%08X", i, (unsigned int)err);
			g_refusedBad++;
			vgxTextureFree(&t);
		}
	}
}

/* ---- running ------------------------------------------------------------ */

static void frame(int only)
{
	vgxFrameBegin();
	vgxFrameDrawOn(vgxGetScreen());
	vgx2dSetBlendMode(VGX_BLEND_NONE);   /* alpha reaches the screen as it is */
	for (int i = 0; i < DRAWN_COUNT; i++)
		if ((only < 0 || only == i) && kTests[i].ran)
			draw(&kTests[i]);
}

static void frame_end(void)
{
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
}

static void label(float x, float y, int i, const char *name, int bad)
{
	char line[48];
	sceClibSnprintf(line, sizeof(line), "%d %s: %s", i + 1, name, bad ? "FAIL" : "PASS");
	vgx2dDrawText(NULL, x, y, 1.0f, bad ? VGX2D_RGBA(255, 80, 70, 255) : VGX2D_RGBA(80, 230, 100, 255), line);
}

int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0;
	int failed = TEST_COUNT;

	sceIoMkdir("ux0:data/vgx", 0777);
	sceIoMkdir(RESULTS_DIR, 0777);
	sceIoRemove(RESULTS_FILE);
	results_line("vgx DXT texture tests, %d tests, %s launch", TEST_COUNT, relay ? "relay" : "normal");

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

	failed = 0;
	for (int i = 0; i < DRAWN_COUNT; i++) {
		Test *t = &kTests[i];
		t->x = (float)(32 + (i % 5) * 184);
		t->y = (float)(48 + (i / 5) * 160);
		/* Logged before drawing: if the GPU hangs, this is the last line. */
		results_line("TEST %d %s: DXT%d %ux%u%s%s", i + 1, t->name, t->kind * 2 + 1, t->w, t->h,
			t->zoom ? ", 2x linear" : "", t->repeat ? ", repeat 2x2" : "");
		err = t->control ? draw_control(i) : 0;
		if (err >= 0)
			err = setup_texture(i);
		if (err < 0) {
			results_line("  texture: 0x%08X", (unsigned int)err);
			t->bad = 1;
		} else {
			t->ran = 1;
			frame(i);
			frame_end();
			check(i);
		}
		failed += t->bad != 0;
		results_line("  %s", t->bad ? "FAIL" : "PASS");
	}
	results_line("TEST %d REFUSED: linear DXT1 and PVRTC", TEST_COUNT);
	check_refused();
	failed += g_refusedBad != 0;
	results_line("  %s", g_refusedBad ? "FAIL" : "PASS");

	frame(-1);
	vgx2dSetBlendMode(VGX_BLEND_ALPHA);
	vgx2dDrawTextf(NULL, 32, 16, 1.0f, VGX2D_WHITE, "VGX DXT TESTS  %d PASS  %d FAIL",
		TEST_COUNT - failed, failed);
	for (int i = 0; i < DRAWN_COUNT; i++)
		label(kTests[i].x, kTests[i].y + 130, i, kTests[i].name, kTests[i].bad);
	label(768, 498, DRAWN_COUNT, "REFUSED", g_refusedBad);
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
	for (int i = 0; i < DRAWN_COUNT; i++)
		vgxTextureFree(&kTests[i].tex);
	vgxFini();
exit:
	vgxTestEnd(failed);
	sceKernelExitProcess(0);
	return 0;
}
