/*
 * Host test of how a scene starts (src/vgx_core.c with the real draw
 * state): the stencil buffer's background value, and the state the clear
 * quad is drawn with after a scene that left the stencil test on. Also
 * how MSAA targets are set up, and that every draw uses a fragment program
 * made for its target's mode; and several scenes on one target in a frame.
 * GXM is a stand-in (standins.c and below).
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
/* vgx_core.c sees the clear shaders as bytes; here they are the stand-in's
 * program structs, so hide the header's declarations. */
#define vgx_clear_v_gxp hidden_clear_v_gxp
#define vgx_clear_f_gxp hidden_clear_f_gxp
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/display.h>
#include <psp2/kernel/threadmgr.h>
#include "standins.h"
#include "vgx_splash.h"
#undef vgx_clear_v_gxp
#undef vgx_clear_f_gxp

static const SceGxmProgramParameter clearV[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 2, 1, 0, 0, "aPosition" },
};
static const SceGxmProgramParameter clearF[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_UNIFORM, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 0, 14, "uClearColor" },
};
const SceGxmProgram vgx_clear_v_gxp[1] = { { 0, 1, clearV } };
const SceGxmProgram vgx_clear_f_gxp[1] = { { 4, 1, clearF } };

/* ---- the rest of GXM and the kernel that vgx_core.c uses -------------- */

static int g_dummy;
static volatile unsigned int g_notification[4];
static int g_backgroundStencil = -1;

/* Every scene begun, and how many times the screen was handed over. */
static const void *g_sceneSurface[16];
static int g_scenes, g_flips;

/* What the last target was made with. */
static struct {
	unsigned int mode, w, h;
	SceGxmColorSurfaceScaleMode scale;
	unsigned int colorW, colorH, depthStride;
	size_t depthBytes;      /* the last vgxAlloc before the surface: stencil */
} g_made;

int sceGxmInitialize(const SceGxmInitializeParams *p) { (void)p; return 0; }
int sceGxmTerminate(void) { return 0; }
int sceGxmCreateContext(const SceGxmContextParams *p, SceGxmContext **c) { (void)p; *c = (SceGxmContext *)&g_dummy; return 0; }
int sceGxmDestroyContext(SceGxmContext *c) { (void)c; return 0; }
void sceGxmFinish(SceGxmContext *c) { (void)c; }
volatile unsigned int *sceGxmGetNotificationRegion(void) { return g_notification; }
int sceGxmCreateRenderTarget(const SceGxmRenderTargetParams *p, SceGxmRenderTarget **t) { g_made.mode = p->multisampleMode; g_made.w = p->width; g_made.h = p->height; *t = (SceGxmRenderTarget *)&g_dummy; return 0; }
int sceGxmDestroyRenderTarget(SceGxmRenderTarget *t) { (void)t; return 0; }
int sceGxmColorSurfaceInit(SceGxmColorSurface *s, SceGxmColorFormat f, SceGxmColorSurfaceType t,
	SceGxmColorSurfaceScaleMode m, SceGxmOutputRegisterSize o, unsigned int w, unsigned int h,
	unsigned int stride, void *d)
{ (void)s; (void)f; (void)t; (void)o; (void)stride; (void)d; g_made.scale = m; g_made.colorW = w; g_made.colorH = h; return 0; }
int sceGxmDepthStencilSurfaceInit(SceGxmDepthStencilSurface *s, SceGxmDepthStencilFormat f,
	SceGxmDepthStencilSurfaceType t, unsigned int stride, void *d, void *st)
{ (void)s; (void)f; (void)t; (void)d; (void)st; g_made.depthStride = stride; g_made.depthBytes = g.allocSize; return 0; }
int sceGxmDepthStencilSurfaceInitDisabled(SceGxmDepthStencilSurface *s) { (void)s; return 0; }
void sceGxmDepthStencilSurfaceSetBackgroundDepth(SceGxmDepthStencilSurface *s, float v) { (void)s; (void)v; }
void sceGxmDepthStencilSurfaceSetBackgroundStencil(SceGxmDepthStencilSurface *s, unsigned char v) { (void)s; g_backgroundStencil = v; }
int sceGxmSyncObjectCreate(SceGxmSyncObject **o) { *o = (SceGxmSyncObject *)&g_dummy; return 0; }
int sceGxmSyncObjectDestroy(SceGxmSyncObject *o) { (void)o; return 0; }
int sceGxmShaderPatcherCreate(const SceGxmShaderPatcherParams *p, SceGxmShaderPatcher **o) { (void)p; *o = (SceGxmShaderPatcher *)&g_dummy; return 0; }
int sceGxmShaderPatcherDestroy(SceGxmShaderPatcher *p) { (void)p; return 0; }
int sceGxmShaderPatcherRegisterProgram(SceGxmShaderPatcher *p, const SceGxmProgram *g_, SceGxmShaderPatcherId *id) { (void)p; (void)g_; *id = (SceGxmShaderPatcherId)&g_dummy; return 0; }
int sceGxmShaderPatcherUnregisterProgram(SceGxmShaderPatcher *p, SceGxmShaderPatcherId id) { (void)p; (void)id; return 0; }
int sceGxmProgramCheck(const SceGxmProgram *p) { (void)p; return 0; }
int sceGxmBeginScene(SceGxmContext *c, unsigned int flags, const SceGxmRenderTarget *t,
	const SceGxmValidRegion *r, SceGxmSyncObject *vs, SceGxmSyncObject *fs,
	const SceGxmColorSurface *cs, const SceGxmDepthStencilSurface *ds)
{ (void)c; (void)flags; (void)t; (void)r; (void)vs; (void)fs; (void)ds; if (g_scenes < 16) g_sceneSurface[g_scenes] = cs; g_scenes++; return 0; }
int sceGxmEndScene(SceGxmContext *c, const SceGxmNotification *v, const SceGxmNotification *f)
{ (void)c; (void)v; *f->address = f->value; return 0; }
int sceGxmPadHeartbeat(const SceGxmColorSurface *s, SceGxmSyncObject *o) { (void)s; (void)o; return 0; }
int sceGxmDisplayQueueAddEntry(SceGxmSyncObject *o, SceGxmSyncObject *n, const void *d) { (void)o; (void)n; (void)d; g_flips++; return 0; }
int sceGxmDisplayQueueFinish(void) { return 0; }
int sceDisplaySetFrameBuf(const SceDisplayFrameBuf *fb, SceDisplaySetBufSync s) { (void)fb; (void)s; return 0; }
int sceDisplayWaitVblankStart(void) { return 0; }
int sceKernelDelayThread(SceUInt us) { (void)us; return 0; }
void *vgxi_VertexUsseAlloc(size_t n, unsigned int *o) { *o = 0; return malloc(n); }
void vgxi_VertexUsseFree(void *p) { free(p); }
void *vgxi_FragmentUsseAlloc(size_t n, unsigned int *o) { *o = 0; return malloc(n); }
void vgxi_FragmentUsseFree(void *p) { free(p); }
static int g_splashRuns;
int vgxSplashRun(const vgxSplashParams *p) { (void)p; g_splashRuns++; return 0; }

/* ---------------------------------------------------------------- tests */

static int g_fail;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); g_fail++; } } while (0)

/* The state each draw was made with. */
static StandinCalls g_atDraw;
static void on_draw(SceGxmPrimitiveType p, SceGxmIndexFormat f, const void *i, unsigned int n)
{
	(void)p; (void)f; (void)i; (void)n;
	g_atDraw = g;
}

/* A one-attribute program for draws of our own. */
static const SceGxmProgram g_drawV = { 0, 1, clearV };
static const SceGxmProgram g_drawF = { 0, 0, NULL };
static SceGxmMultisampleMode g_drawMode[16];
static int g_draws;
static void on_draw_mode(SceGxmPrimitiveType p, SceGxmIndexFormat f, const void *i, unsigned int n)
{
	(void)p; (void)f; (void)i; (void)n;
	if (g_draws < 16)
		g_drawMode[g_draws] = standin_fragment_mode(g.fragment);
	g_draws++;
}

static void test_msaa(void)
{
	const SceGxmMultisampleMode NONE = SCE_GXM_MULTISAMPLE_NONE, X2 = SCE_GXM_MULTISAMPLE_2X, X4 = SCE_GXM_MULTISAMPLE_4X;
	vgxInitParams ip;
	vgxInitParamsDefault(&ip);
	CHECK(ip.multisample == NONE);

	/* A mode GXM doesn't have. */
	ip.multisample = (SceGxmMultisampleMode)3;
	CHECK(vgxInit(&ip) < 0);

	/* The screen: the same pixels, more depth samples. */
	ip.multisample = X2;
	CHECK(vgxInit(&ip) == 0);
	CHECK(g_made.mode == X2 && g_made.w == 960 && g_made.h == 544);
	CHECK(g_made.scale == SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE);
	CHECK(g_made.colorW == 960 && g_made.colorH == 544);
	CHECK(g_made.depthStride == 960 && g_made.depthBytes == 960 * 544 * 4 * 2);
	vgxFini();
	ip.multisample = X4;
	CHECK(vgxInit(&ip) == 0);
	CHECK(g_made.mode == X4 && g_made.scale == SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE);
	CHECK(g_made.depthStride == 1920 && g_made.depthBytes == 960 * 544 * 4 * 4);

	/* Texture targets choose their own mode, whatever the screen's is. */
	static uint32_t texels[104 * 50];
	vgxTexture tex;
	memset(&tex, 0, sizeof(tex));
	tex.data = texels;
	tex.width = 100;
	tex.height = 50;
	tex.bytesPerTexel = 4;
	tex.stride = 416;
	tex.format = SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
	vgxRenderTarget *none = NULL, *two = NULL, *four = NULL, *bad = NULL;
	CHECK(vgxRenderTargetCreateFromTexture(&none, &tex, VGX_TARGET_DEPTH) == 0);
	CHECK(g_made.mode == NONE && g_made.scale == SCE_GXM_COLOR_SURFACE_SCALE_NONE);
	CHECK(g_made.depthStride == 128 && g_made.depthBytes == 128 * 64 * 4);
	CHECK(vgxRenderTargetCreateFromTexture(&two, &tex, VGX_TARGET_DEPTH | VGX_TARGET_MSAA_2X) == 0);
	CHECK(g_made.mode == X2 && g_made.w == 100 && g_made.h == 50);
	CHECK(g_made.scale == SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE);
	CHECK(g_made.depthStride == 128 && g_made.depthBytes == 128 * 64 * 4 * 2);
	CHECK(vgxRenderTargetCreateFromTexture(&four, &tex, VGX_TARGET_DEPTH | VGX_TARGET_MSAA_4X) == 0);
	CHECK(g_made.mode == X4 && g_made.colorW == 100 && g_made.colorH == 50);
	CHECK(g_made.depthStride == 256 && g_made.depthBytes == 128 * 64 * 4 * 4);
	CHECK(vgxRenderTargetCreateFromTexture(&bad, &tex, VGX_TARGET_MSAA_2X | VGX_TARGET_MSAA_4X) == -1);
	CHECK(bad == NULL);

	/* One program on all of them in a frame: the clear and the draw each
	 * use a fragment program for the target's mode. */
	vgxVertexLayout l;
	vgxProgram prog;
	static float verts[6];
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0);
	vgxVertexLayoutSetStride(&l, 0, 8);
	CHECK(vgxProgramInit(&prog, &g_drawV, &g_drawF, &l) == 0);
	standin_draw_hook = on_draw_mode;
	vgxRenderTarget *order[4] = { none, two, four, vgxGetScreen() };
	const SceGxmMultisampleMode want[4] = { NONE, X2, X4, X4 };
	unsigned int variants = 0;
	vgxBindProgram(&prog);
	vgxBindVertexBuffer(0, verts);
	for (int frame = 0; frame < 2; frame++) {
		g_draws = 0;
		vgxFrameBegin();
		for (int i = 0; i < 4; i++) {
			CHECK(vgxFrameDrawOn(order[i]) == 0);
			CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
		}
		vgxFrameEnd();
		CHECK(g_draws == 8);
		for (int i = 0; i < 8; i++)
			CHECK(g_drawMode[i] == want[i / 2]);
		/* The second frame finds the ones the first made. */
		if (frame == 0)
			variants = prog.variantCount;
		CHECK(prog.variantCount == variants);
	}

	/* Six blend settings, the most before MSAA, still fit in every mode. */
	SceGxmBlendInfo blend;
	memset(&blend, 0, sizeof(blend));
	blend.colorMask = SCE_GXM_COLOR_MASK_ALL;
	vgxFrameBegin();
	for (int i = 0; i < 3; i++) {
		CHECK(vgxFrameDrawOn(order[i]) == 0);
		for (int b = 0; b < 6; b++) {
			blend.colorSrc = (uint8_t)b;
			vgxSetBlendInfo(b ? &blend : NULL);
			CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
			CHECK(standin_fragment_mode(g.fragment) == want[i]);
		}
	}
	vgxFrameEnd();
	vgxSetBlendInfo(NULL);

	vgxProgramFini(&prog);
	vgxRenderTargetDelete(none);
	vgxRenderTargetDelete(two);
	vgxRenderTargetDelete(four);
	vgxFini();
}

/* Screen, texture, screen, texture in one frame: every scene starts, and
 * the screen is shown once, when the frame ends. */
static void test_scenes(void)
{
	vgxInitParams ip;
	vgxInitParamsDefault(&ip);
	CHECK(vgxInit(&ip) == 0);
	static uint32_t texels[64 * 64];
	vgxTexture tex;
	memset(&tex, 0, sizeof(tex));
	tex.data = texels;
	tex.width = tex.height = 64;
	tex.bytesPerTexel = 4;
	tex.stride = 256;
	tex.format = SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
	vgxRenderTarget *rt = NULL, *screen = vgxGetScreen();
	CHECK(vgxRenderTargetCreateFromTexture(&rt, &tex, 0) == 0);
	const void *first = NULL;
	for (int frame = 0; frame < 3; frame++) {
		g_scenes = g_flips = 0;
		standins_reset_counts();
		vgxRenderTargetSetClear(screen, VGX_CLEAR_ALL, 0x000000FF, 1.0f);
		vgxFrameBegin();
		CHECK(vgxFrameDrawOn(screen) == 0 && g.draw == 1);
		CHECK(vgxFrameDrawOn(screen) == 0 && g_scenes == 1);  /* already open */
		CHECK(vgxFrameDrawOn(rt) == 0 && g.draw == 2);
		CHECK(g_flips == 0);
		/* Back to the screen, to go on with its picture: no clear. */
		vgxRenderTargetSetClear(screen, VGX_CLEAR_DEPTH, 0, 1.0f);
		CHECK(vgxFrameDrawOn(screen) == 0 && g.draw == 2);
		CHECK(vgxFrameDrawOn(rt) == 0 && g.draw == 3);
		CHECK(g_flips == 0 && vgxGetFrameCount() == (uint32_t)frame);
		vgxFrameEnd();
		CHECK(g_scenes == 4 && g_flips == 1 && vgxGetFrameCount() == (uint32_t)frame + 1);
		/* The same buffer for both, and the other one next frame. */
		CHECK(g_sceneSurface[0] == g_sceneSurface[2] && g_sceneSurface[1] == g_sceneSurface[3]);
		CHECK(frame != 1 || g_sceneSurface[0] != first);
		CHECK(frame != 2 || g_sceneSurface[0] == first);
		if (frame == 0)
			first = g_sceneSurface[0];
	}
	/* A frame that never draws on the screen shows nothing. */
	g_flips = 0;
	vgxFrameBegin();
	CHECK(vgxFrameDrawOn(rt) == 0);
	vgxFrameEnd();
	CHECK(g_flips == 0 && vgxGetFrameCount() == 3);
	vgxRenderTargetDelete(rt);
	vgxFini();
}

int main(void)
{
	vgxInitParams ip;
	vgxInitParamsDefault(&ip);
	CHECK(vgxInit(&ip) == 0);
	/* The splash is only shown when the game asks for it. */
	CHECK(g_splashRuns == 0 && vgxGetFrameCount() == 0);
	standin_draw_hook = on_draw;

	/* The screen's stencil starts every scene at 0. */
	CHECK(g_backgroundStencil == 0);

	/* A scene that ends with the stencil test on, faces different. */
	vgxFrameBegin();
	CHECK(vgxFrameDrawOn(vgxGetScreen()) == 0);
	vgxSetStencilTest(1);
	vgxSetStencilFunc(VGX_FACE_BOTH, SCE_GXM_STENCIL_FUNC_EQUAL, 1, 0xFF, 0xFF);
	vgxSetStencilOp(VGX_FACE_FRONT, SCE_GXM_STENCIL_OP_REPLACE, SCE_GXM_STENCIL_OP_REPLACE,
	                SCE_GXM_STENCIL_OP_REPLACE);
	vgxFrameEnd();
	CHECK(g.stencil[0].func == SCE_GXM_STENCIL_FUNC_EQUAL);

	/* The next clear must cover the target and leave the stencil at 0. */
	standins_reset_counts();
	vgxFrameBegin();
	CHECK(vgxFrameDrawOn(vgxGetScreen()) == 0);
	CHECK(g.draw == 1);
	CHECK(g_atDraw.stencil[0].func == SCE_GXM_STENCIL_FUNC_ALWAYS);
	CHECK(g_atDraw.stencil[0].fail == SCE_GXM_STENCIL_OP_KEEP);
	CHECK(g_atDraw.stencil[0].depthFail == SCE_GXM_STENCIL_OP_KEEP);
	CHECK(g_atDraw.stencil[0].depthPass == SCE_GXM_STENCIL_OP_KEEP);
	CHECK(g_atDraw.twoSided == SCE_GXM_TWO_SIDED_DISABLED);
	/* And the game's state is back for its own draws. */
	CHECK(g.stencil[0].func == SCE_GXM_STENCIL_FUNC_EQUAL);
	CHECK(g.stencil[1].depthPass == SCE_GXM_STENCIL_OP_REPLACE); /* vgx's front, GXM's back */
	CHECK(g.twoSided == SCE_GXM_TWO_SIDED_ENABLED);
	vgxFrameEnd();

	/* An offscreen target with depth gets the same background value. */
	vgxTexture tex;
	memset(&tex, 0, sizeof(tex));
	static uint32_t texels[64 * 64];
	tex.data = texels;
	tex.width = tex.height = 64;
	tex.bytesPerTexel = 4;
	tex.stride = 256;
	tex.format = SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
	vgxRenderTarget *rt = NULL;
	g_backgroundStencil = -1;
	CHECK(vgxRenderTargetCreateFromTexture(&rt, &tex, VGX_TARGET_DEPTH) == 0);
	CHECK(g_backgroundStencil == 0);
	vgxRenderTargetDelete(rt);

	vgxFini();
	test_msaa();
	test_scenes();
	if (g_fail) {
		printf("%d checks failed\n", g_fail);
		return 1;
	}
	printf("core clear test: all checks passed\n");
	return 0;
}
