/*
 * Host test of how a scene starts (src/vgx_core.c with the real draw
 * state): the stencil buffer's background value, and the state the clear
 * quad is drawn with after a scene that left the stencil test on. GXM is
 * a stand-in (standins.c and below).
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

int sceGxmInitialize(const SceGxmInitializeParams *p) { (void)p; return 0; }
int sceGxmTerminate(void) { return 0; }
int sceGxmCreateContext(const SceGxmContextParams *p, SceGxmContext **c) { (void)p; *c = (SceGxmContext *)&g_dummy; return 0; }
int sceGxmDestroyContext(SceGxmContext *c) { (void)c; return 0; }
void sceGxmFinish(SceGxmContext *c) { (void)c; }
volatile unsigned int *sceGxmGetNotificationRegion(void) { return g_notification; }
int sceGxmCreateRenderTarget(const SceGxmRenderTargetParams *p, SceGxmRenderTarget **t) { (void)p; *t = (SceGxmRenderTarget *)&g_dummy; return 0; }
int sceGxmDestroyRenderTarget(SceGxmRenderTarget *t) { (void)t; return 0; }
int sceGxmColorSurfaceInit(SceGxmColorSurface *s, SceGxmColorFormat f, SceGxmColorSurfaceType t,
	SceGxmColorSurfaceScaleMode m, SceGxmOutputRegisterSize o, unsigned int w, unsigned int h,
	unsigned int stride, void *d)
{ (void)s; (void)f; (void)t; (void)m; (void)o; (void)w; (void)h; (void)stride; (void)d; return 0; }
int sceGxmDepthStencilSurfaceInit(SceGxmDepthStencilSurface *s, SceGxmDepthStencilFormat f,
	SceGxmDepthStencilSurfaceType t, unsigned int stride, void *d, void *st)
{ (void)s; (void)f; (void)t; (void)stride; (void)d; (void)st; return 0; }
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
{ (void)c; (void)flags; (void)t; (void)r; (void)vs; (void)fs; (void)cs; (void)ds; return 0; }
int sceGxmEndScene(SceGxmContext *c, const SceGxmNotification *v, const SceGxmNotification *f)
{ (void)c; (void)v; *f->address = f->value; return 0; }
int sceGxmPadHeartbeat(const SceGxmColorSurface *s, SceGxmSyncObject *o) { (void)s; (void)o; return 0; }
int sceGxmDisplayQueueAddEntry(SceGxmSyncObject *o, SceGxmSyncObject *n, const void *d) { (void)o; (void)n; (void)d; return 0; }
int sceGxmDisplayQueueFinish(void) { return 0; }
int sceDisplaySetFrameBuf(const SceDisplayFrameBuf *fb, SceDisplaySetBufSync s) { (void)fb; (void)s; return 0; }
int sceDisplayWaitVblankStart(void) { return 0; }
int sceKernelDelayThread(SceUInt us) { (void)us; return 0; }
void *vgxi_VertexUsseAlloc(size_t n, unsigned int *o) { *o = 0; return malloc(n); }
void vgxi_VertexUsseFree(void *p) { free(p); }
void *vgxi_FragmentUsseAlloc(size_t n, unsigned int *o) { *o = 0; return malloc(n); }
void vgxi_FragmentUsseFree(void *p) { free(p); }
int vgxSplashRun(const vgxSplashParams *p) { (void)p; return 0; }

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

int main(void)
{
	vgxInitParams ip;
	vgxInitParamsDefault(&ip);
	ip.noSplash = 1;
	CHECK(vgxInit(&ip) == 0);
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
	if (g_fail) {
		printf("%d checks failed\n", g_fail);
		return 1;
	}
	printf("core clear test: all checks passed\n");
	return 0;
}
