/*
 * vgx mipmap test pack.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Tests 1 to 10 give every mip level its own random picture, draw each
 * level at its own size and compare every pixel. Tests 11 to 15 give each
 * level one color and check which levels the GPU mixes as a texture gets
 * smaller; test 16 does that on a floor receding to the horizon. Results
 * are written before the next test starts:
 *   ux0:data/vgx/VGXI00001/results.txt  every launch
 *   ux0:data/vgx/VGXI00001/log.txt      relay runs (see vgx_test.h)
 *
 * At the end the textures are drawn again in one frame with their results.
 * A normal launch waits for START; a relay run saves "plane" and "results".
 */
#include <math.h>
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

#define TITLEID "VGXI00001"
#define RESULTS_DIR "ux0:data/vgx/" TITLEID
#define RESULTS_FILE RESULTS_DIR "/results.txt"

#define TOLERANCE 3       /* per channel, in 1/255 steps */
#define MAX_W 100
#define MAX_H 70

extern const unsigned char texture_v_gxp[], texture_tint_f_gxp[];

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

/* ---- pictures ---------------------------------------------------------- */

typedef enum { DXT1, DXT3, DXT5, RGBA } Kind;

static const SceGxmTextureFormat kFormat[4] = {
	SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR, SCE_GXM_TEXTURE_FORMAT_UBC2_ABGR,
	SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR,
};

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

typedef struct {
	const char *name;             /* shown on screen */
	Kind kind;
	vgxTexLayout layout;
	unsigned int w, h;
	vgxMemType mem;
	unsigned int extra;           /* extra blocks or texels per source row */
	int generate;                 /* levels made by vgxTextureGenerateMips */
	float x, y;
	vgxTexture tex;
	int ran, bad;
} Picture;

static Picture kPictures[] = {
	{ .name = "LINEAR", .kind = RGBA, .layout = VGX_TEX_LINEAR, .w = 64, .h = 64 },
	{ .name = "SWIZZLED", .kind = RGBA, .layout = VGX_TEX_SWIZZLED, .w = 64, .h = 32 },
	{ .name = "LINEAR 100X52", .kind = RGBA, .layout = VGX_TEX_LINEAR, .w = 100, .h = 52 },
	{ .name = "30X18 VRAM", .kind = RGBA, .layout = VGX_TEX_LINEAR, .w = 30, .h = 18, .mem = VGX_MEM_VRAM },
	{ .name = "DXT1", .kind = DXT1, .layout = VGX_TEX_SWIZZLED, .w = 64, .h = 64 },
	{ .name = "DXT5 60X36", .kind = DXT5, .layout = VGX_TEX_SWIZZLED, .w = 60, .h = 36 },
	{ .name = "DXT1 9X70", .kind = DXT1, .layout = VGX_TEX_SWIZZLED, .w = 9, .h = 70 },
	{ .name = "PITCH", .kind = DXT3, .layout = VGX_TEX_SWIZZLED, .w = 100, .h = 52, .extra = 3 },
	{ .name = "MADE", .kind = RGBA, .layout = VGX_TEX_SWIZZLED, .w = 64, .h = 64, .generate = 1 },
	{ .name = "MADE 60X36", .kind = RGBA, .layout = VGX_TEX_LINEAR, .w = 60, .h = 36, .generate = 1 },
};
#define PICTURES ((int)(sizeof(kPictures) / sizeof(kPictures[0])))

static uint8_t g_src[(MAX_W + 8) * MAX_H * 4];
static uint8_t g_ref[MAX_H][MAX_W][4];

static unsigned int dim(unsigned int v, unsigned int level) { return v >> level ? v >> level : 1; }

/* The power of two GXM takes a side for when it picks levels. */
static float gpu_side(unsigned int v)
{
	unsigned int p = 1;
	while (p * 2 <= v)
		p *= 2;
	return (float)(v * 2 >= p * 3 ? p * 2 : p);
}

/* Random texels or blocks for a level of picture i, and what they decode
 * to. Generated levels: the average of 2x2 of the level before, which
 * must be in g_ref. */
static unsigned int make_level(int i, unsigned int level)
{
	const Picture *t = &kPictures[i];
	unsigned int w = dim(t->w, level), h = dim(t->h, level);
	if (t->generate && level) {
		unsigned int pw = dim(t->w, level - 1), ph = dim(t->h, level - 1);
		for (unsigned int y = 0; y < h; y++)
			for (unsigned int x = 0; x < w; x++)
				for (int c = 0; c < 4; c++) {
					unsigned int x1 = x * 2 + 1 < pw ? x * 2 + 1 : x * 2;
					unsigned int y1 = y * 2 + 1 < ph ? y * 2 + 1 : y * 2;
					g_ref[y][x][c] = (uint8_t)((g_ref[y * 2][x * 2][c] + g_ref[y * 2][x1][c] +
						g_ref[y1][x * 2][c] + g_ref[y1][x1][c] + 2) / 4);
				}
		return 0;
	}
	unsigned int bytes = t->kind == RGBA ? 4 : t->kind == DXT1 ? 8 : 16;
	unsigned int pitch = ((t->kind == RGBA ? w : (w + 3) / 4) + t->extra) * bytes;
	uint32_t seed = 1000u + (uint32_t)i * 16 + level;
	for (size_t n = 0; n < sizeof(g_src); n++) {
		seed = seed * 1664525u + 1013904223u;
		g_src[n] = (uint8_t)(seed >> 24);
	}
	for (unsigned int y = 0; y < h; y++)
		for (unsigned int x = 0; x < w; x++) {
			int c[4];
			if (t->kind == RGBA) {
				memcpy(g_ref[y][x], g_src + y * pitch + x * 4, 4);
				continue;
			}
			decode(t->kind, g_src + y / 4 * pitch + x / 4 * bytes, x & 3, y & 3, c);
			for (int k = 0; k < 4; k++)
				g_ref[y][x][k] = (uint8_t)c[k];
		}
	return pitch;
}

static int setup_picture(int i)
{
	Picture *t = &kPictures[i];
	int err = vgxTextureInitMips(&t->tex, t->w, t->h, kFormat[t->kind], t->layout, t->mem, 0);
	for (unsigned int l = 0; err >= 0 && l < (t->generate ? 1 : t->tex.mipCount); l++) {
		unsigned int pitch = make_level(i, l);
		err = vgxTextureUploadLevel(&t->tex, l, g_src, t->extra ? pitch : 0);
	}
	return err >= 0 && t->generate ? vgxTextureGenerateMips(&t->tex) : err;
}

/* Draw tex centered on its middle, texel step 2^lod of level 0 per pixel. */
static void draw_scaled(vgxTexture *tex, float x, float y, float w, float h, float lod)
{
	float du = 0.5f * w * exp2f(lod) / (float)tex->width, dv = 0.5f * h * exp2f(lod) / (float)tex->height;
	const float xy[8] = { x, y, x + w, y, x + w, y + h, x, y + h };
	const float uv[8] = { 0.5f - du, 0.5f - dv, 0.5f + du, 0.5f - dv, 0.5f + du, 0.5f + dv, 0.5f - du, 0.5f + dv };
	const uint32_t white[4] = { VGX2D_WHITE, VGX2D_WHITE, VGX2D_WHITE, VGX2D_WHITE };
	vgx2dDrawQuad(tex, xy, uv, white);
}

/* Level 0 on the left, the others below each other beside it. */
static void level_place(const Picture *t, unsigned int level, float *x, float *y)
{
	*x = t->x + (level ? (float)t->w + 2 : 0);
	*y = t->y;
	for (unsigned int l = 1; l < level; l++)
		*y += (float)dim(t->h, l) + 2;
}

static void draw_picture(Picture *t)
{
	/* Only the nearest level, with the bias that makes up for how the GPU
	 * takes sizes that aren't powers of two. */
	vgxTextureSetLod(&t->tex, SCE_GXM_TEXTURE_MIP_FILTER_DISABLED, log2f((float)t->w / gpu_side(t->w)));
	for (unsigned int l = 0; l < t->tex.mipCount; l++) {
		float x, y;
		level_place(t, l, &x, &y);
		draw_scaled(&t->tex, x, y, (float)dim(t->w, l), (float)dim(t->h, l), (float)l);
	}
}

static const uint8_t *frame_pixels(unsigned int *stride)
{
	unsigned int w, h;
	void *data;
	return vgxTestGetLastFrame(&data, &w, &h, stride) < 0 ? NULL : data;
}

static void check_picture(int i)
{
	Picture *t = &kPictures[i];
	unsigned int stride;
	const uint8_t *px = frame_pixels(&stride);
	int most = 0;
	if (!px) {
		t->bad = 1;
		return;
	}
	for (unsigned int l = 0; l < t->tex.mipCount; l++) {
		float fx, fy;
		int wrong = 0;
		make_level(i, l);
		level_place(t, l, &fx, &fy);
		for (unsigned int y = 0; y < dim(t->h, l); y++)
			for (unsigned int x = 0; x < dim(t->w, l); x++) {
				const uint8_t *got = px + (((size_t)fy + y) * stride + (size_t)fx + x) * 4;
				const uint8_t *want = g_ref[y][x];
				int off = 0;
				for (int c = 0; c < 4; c++) {
					int d = got[c] > want[c] ? got[c] - want[c] : want[c] - got[c];
					off = d > off ? d : off;
				}
				most = off > most ? off : most;
				if (off > TOLERANCE && ++wrong <= 2)
					results_line("  level %u (%u,%u): got %02X%02X%02X%02X want %02X%02X%02X%02X", l, x, y,
						got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
			}
		if (wrong)
			results_line("  level %u: %d pixels wrong", l, wrong);
		t->bad += wrong;
	}
	results_line("  %u levels, %d pixels wrong, largest difference %d", t->tex.mipCount, t->bad, most);
}

/* ---- level choice ------------------------------------------------------- */

#define STEP 32                   /* green per level in the one-color textures */
#define SQUARES 32                /* from half a level below 0, 1/4 apart */

typedef struct {
	const char *name;
	unsigned int w, h, count;     /* count 0: all levels */
	SceGxmTextureMipFilter filter;
	float bias;                   /* passed to vgxTextureSetLod */
	float shift;                  /* levels the bias should move the choice */
	int tolerance;
	float x, y;
	vgxTexture tex;
	int ran, bad;
} Sweep;

static Sweep kSweeps[] = {
	{ .name = "NEAREST", .w = 64, .h = 64, .filter = SCE_GXM_TEXTURE_MIP_FILTER_DISABLED, .tolerance = 2 },
	{ .name = "TRILINEAR", .w = 64, .h = 64, .filter = SCE_GXM_TEXTURE_MIP_FILTER_ENABLED, .tolerance = 2 },
	{ .name = "BIAS", .w = 64, .h = 64, .filter = SCE_GXM_TEXTURE_MIP_FILTER_ENABLED, .bias = 1.5f, .shift = 1.5f, .tolerance = 2 },
	{ .name = "3 LEVELS", .w = 64, .h = 64, .count = 3, .filter = SCE_GXM_TEXTURE_MIP_FILTER_ENABLED, .tolerance = 2 },
	/* log2(100 / 128), as vgx.h says: back to where 64x64 is, but for the
	 * bias's steps and the GPU's rough log2. */
	{ .name = "100X52", .w = 100, .h = 52, .filter = SCE_GXM_TEXTURE_MIP_FILTER_ENABLED, .bias = -0.356f, .tolerance = 6 },
};
#define SWEEPS ((int)(sizeof(kSweeps) / sizeof(kSweeps[0])))

/* A texture whose level l is all green l * STEP. */
static int setup_colors(vgxTexture *tex, unsigned int w, unsigned int h, unsigned int count)
{
	int err = vgxTextureInitMips(tex, w, h, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_RAM, count);
	for (unsigned int l = 0; err >= 0 && l < tex->mipCount; l++) {
		for (size_t i = 0; i < sizeof(g_src); i += 4) {
			g_src[i] = (uint8_t)(255 - l * STEP);
			g_src[i + 1] = (uint8_t)(l * STEP);
			g_src[i + 2] = 64;
			g_src[i + 3] = 255;
		}
		err = vgxTextureUploadLevel(tex, l, g_src, 0);
	}
	return err;
}

/* The level the GPU works out for a texel step of 2^lod: its log2 is a
 * straight line between whole levels. */
static float gpu_level(float lod)
{
	float whole = floorf(lod);
	return whole + exp2f(lod - whole) - 1.0f;
}

static float square_lod(int k) { return -0.5f + 0.25f * (float)k; }

static void draw_sweep(Sweep *t)
{
	for (int k = 0; k < SQUARES; k++)
		draw_scaled(&t->tex, t->x + (float)(k % 16) * 10, t->y + (float)(k / 16) * 10, 8, 8, square_lod(k));
}

static void check_sweep(Sweep *t)
{
	unsigned int stride;
	const uint8_t *px = frame_pixels(&stride);
	int most = 0;
	if (!px) {
		t->bad = 1;
		return;
	}
	for (int k = 0; k < SQUARES; k++) {
		float level = gpu_level(square_lod(k)) + t->shift, last = (float)(t->tex.mipCount - 1);
		if (t->filter == SCE_GXM_TEXTURE_MIP_FILTER_DISABLED)
			level = floorf(level + 0.5f);
		level = level < 0 ? 0 : level > last ? last : level;
		int got = px[(((size_t)t->y + (size_t)(k / 16) * 10 + 4) * stride + (size_t)t->x + (size_t)(k % 16) * 10 + 4) * 4 + 1];
		int want = (int)(level * STEP + 0.5f), off = got > want ? got - want : want - got;
		most = off > most ? off : most;
		if (off > t->tolerance && ++t->bad <= 6)
			results_line("  step 2^%d/4: green %d want %d", k - 2, got, want);
	}
	results_line("  %d of %d squares wrong, largest difference %d/%d of a level", t->bad, SQUARES, most, STEP);
}

/* ---- the plane ---------------------------------------------------------- */

typedef struct { float x, y, z, u, v; } Vertex;

#define TILES 2.0f                /* texture repeats per unit of floor */

static vgxProgram g_prog;
static vgxTexture g_plane;
static int g_planeBad;

/* A floor one unit below the eye. Square pixels, 480 to a unit at
 * distance 1, horizon in the middle of the screen. */
static int draw_plane(void)
{
	static const float m[16] = { 1, 0, 0, 0,  0, 480.0f / 272.0f, 0, 0,  0, 0, 0, 1,  0, 0, 0, 0 };
	static const float white[4] = { 1, 1, 1, 1 };
	Vertex *v = vgxFrameAlloc(4 * sizeof(Vertex), 16);
	if (!v)
		return -1;
	for (int k = 0; k < 4; k++) {
		float x = k & 1 ? 40.0f : -40.0f, z = k >> 1 ? 40.0f : 1.0f;
		v[k] = (Vertex){ x, -1, z, x * TILES, z * TILES };
	}
	vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
	vgxBindProgram(&g_prog);
	vgxProgramSetUniformByName(&g_prog, VGX_STAGE_VERTEX, "wvp", 16, m);
	vgxProgramSetUniformByName(&g_prog, VGX_STAGE_FRAGMENT, "uTintColor", 4, white);
	vgxBindTexture(vgxProgramGetSampler(&g_prog, "tex"), &g_plane);
	vgxBindVertexBuffer(0, v);
	return vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
}

static int setup_plane(void)
{
	vgxVertexLayout l;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 0);
	vgxVertexLayoutAdd(&l, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 12);
	vgxVertexLayoutSetStride(&l, 0, sizeof(Vertex));
	int err = vgxProgramInit(&g_prog, (const SceGxmProgram *)texture_v_gxp,
		(const SceGxmProgram *)texture_tint_f_gxp, &l);
	if (err >= 0)
		err = setup_colors(&g_plane, 64, 64, 0);
	if (err < 0)
		return err;
	vgxTextureSetFilter(&g_plane, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
	vgxTextureSetWrap(&g_plane, SCE_GXM_TEXTURE_ADDR_REPEAT, SCE_GXM_TEXTURE_ADDR_REPEAT);
	return 0;
}

/* On the row at distance z a pixel down is z * z / 480 units further, by
 * far the longest step near the middle columns. Smooth all the way: each
 * row is no nearer a level than the one below it. */
static void check_plane(void)
{
	unsigned int stride;
	const uint8_t *px = frame_pixels(&stride);
	int most = 0;
	if (!px) {
		g_planeBad = 1;
		return;
	}
	for (int x = 400; x <= 560; x += 40) {
		int below = 0;
		for (int y = 543; y >= 300; y--) {
			float z = 480.0f / ((float)y + 0.5f - 272.0f);
			float level = gpu_level(log2f(64.0f * TILES * z * z / 480.0f));
			level = level < 0 ? 0 : level > 6 ? 6 : level;
			int got = px[((size_t)y * stride + (size_t)x) * 4 + 1];
			int want = (int)(level * STEP + 0.5f), off = got > want ? got - want : want - got;
			most = off > most ? off : most;
			if ((off > STEP / 4 || got + 1 < below) && ++g_planeBad <= 6)
				results_line("  (%d,%d): green %d want %d, %d below", x, y, got, want, below);
			below = got;
		}
	}
	results_line("  %d pixels wrong, largest difference %d/%d of a level", g_planeBad, most, STEP);
}

/* ---- running ------------------------------------------------------------ */

static int g_refusedBad;

/* Calls vgx must refuse. */
static void check_refused(void)
{
	vgxTexture t;
	uint8_t texel[4] = { 0 };
	int ok = vgxTextureInitMips(&t, 64, 16, kFormat[RGBA], VGX_TEX_LINEAR, VGX_MEM_RAM, 8) < 0 && !t.data;
	ok &= vgxTextureInitMips(&t, 100, 52, kFormat[RGBA], VGX_TEX_SWIZZLED, VGX_MEM_RAM, 0) < 0 && !t.data;
	ok &= vgxTextureInitMips(&t, 8, 8, kFormat[DXT1], VGX_TEX_SWIZZLED, VGX_MEM_RAM, 2) == 0;
	ok &= vgxTextureUploadLevel(&t, 2, texel, 0) < 0 && vgxTextureGenerateMips(&t) < 0;
	vgxTextureFree(&t);
	g_refusedBad = !ok;
}

static void frame_begin(void)
{
	vgxFrameBegin();
	vgxFrameDrawOn(vgxGetScreen());
	vgx2dSetBlendMode(VGX_BLEND_NONE);   /* alpha reaches the screen as it is */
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

#define TEST_COUNT (PICTURES + SWEEPS + 2)

int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0;
	int failed = TEST_COUNT;

	sceIoMkdir("ux0:data/vgx", 0777);
	sceIoMkdir(RESULTS_DIR, 0777);
	sceIoRemove(RESULTS_FILE);
	results_line("vgx mipmap tests, %d tests, %s launch", TEST_COUNT, relay ? "relay" : "normal");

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
	for (int i = 0; i < PICTURES; i++) {
		Picture *t = &kPictures[i];
		t->x = (float)(32 + (i % 5) * 184);
		t->y = (float)(48 + (i / 5) * 130);
		/* Logged before drawing: if the GPU hangs, this is the last line. */
		results_line("TEST %d %s: %ux%u", i + 1, t->name, t->w, t->h);
		err = setup_picture(i);
		if (err < 0) {
			results_line("  texture: 0x%08X", (unsigned int)err);
			t->bad = 1;
		} else {
			t->ran = 1;
			frame_begin();
			draw_picture(t);
			frame_end();
			check_picture(i);
		}
		failed += t->bad != 0;
		results_line("  %s", t->bad ? "FAIL" : "PASS");
	}
	for (int i = 0; i < SWEEPS; i++) {
		Sweep *t = &kSweeps[i];
		t->x = (float)(32 + (i % 5) * 184);
		t->y = 320;
		results_line("TEST %d %s: %ux%u", PICTURES + i + 1, t->name, t->w, t->h);
		err = setup_colors(&t->tex, t->w, t->h, t->count);
		if (err >= 0)
			err = vgxTextureSetLod(&t->tex, t->filter, t->bias);
		if (err < 0) {
			results_line("  texture: 0x%08X", (unsigned int)err);
			t->bad = 1;
		} else {
			t->ran = 1;
			frame_begin();
			draw_sweep(t);
			frame_end();
			check_sweep(t);
		}
		failed += t->bad != 0;
		results_line("  %s", t->bad ? "FAIL" : "PASS");
	}
	results_line("TEST %d PLANE: a floor receding to the horizon", TEST_COUNT - 1);
	err = setup_plane();
	if (err >= 0) {
		frame_begin();
		err = draw_plane();
		frame_end();
	}
	if (err < 0) {
		results_line("  plane: 0x%08X", (unsigned int)err);
		g_planeBad = 1;
	} else {
		check_plane();
		if (relay)
			vgxTestScreenshot("plane");
	}
	failed += g_planeBad != 0;
	results_line("  %s", g_planeBad ? "FAIL" : "PASS");
	results_line("TEST %d REFUSED: too many levels, swizzled 100x52, level 2 of 2, DXT averages", TEST_COUNT);
	check_refused();
	failed += g_refusedBad;
	results_line("  %s", g_refusedBad ? "FAIL" : "PASS");

	frame_begin();
	for (int i = 0; i < PICTURES; i++)
		if (kPictures[i].ran)
			draw_picture(&kPictures[i]);
	for (int i = 0; i < SWEEPS; i++)
		if (kSweeps[i].ran)
			draw_sweep(&kSweeps[i]);
	vgx2dSetBlendMode(VGX_BLEND_ALPHA);
	vgx2dDrawTextf(NULL, 32, 16, 1.0f, VGX2D_WHITE, "VGX MIPMAP TESTS  %d PASS  %d FAIL",
		TEST_COUNT - failed, failed);
	for (int i = 0; i < PICTURES; i++)
		label(kPictures[i].x, kPictures[i].y + 90, i, kPictures[i].name, kPictures[i].bad);
	for (int i = 0; i < SWEEPS; i++)
		label(kSweeps[i].x, kSweeps[i].y + 30, PICTURES + i, kSweeps[i].name, kSweeps[i].bad);
	label(32, 400, TEST_COUNT - 2, "PLANE", g_planeBad);
	label(216, 400, TEST_COUNT - 1, "REFUSED", g_refusedBad);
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
	vgxProgramFini(&g_prog);
	vgxTextureFree(&g_plane);
	for (int i = 0; i < PICTURES; i++)
		vgxTextureFree(&kPictures[i].tex);
	for (int i = 0; i < SWEEPS; i++)
		vgxTextureFree(&kSweeps[i].tex);
	vgxFini();
exit:
	vgxTestEnd(failed);
	sceKernelExitProcess(0);
	return 0;
}
