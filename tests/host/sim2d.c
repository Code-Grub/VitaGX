/*
 * A small software stand-in for the Vita's GPU and vgx's core, so the 2D,
 * stencil, DXT, mipmap and MSAA test packs (examples/sprite2d, stencil,
 * dxt, mipmap and msaa) can run on a PC with the real
 * vgx2d, draw, program and texture code. It rasterizes the triangles each
 * sceGxmDraw sends (pixel centres, alpha / add / multiply blending,
 * point and linear sampling with clamping, region clip rounded out to
 * 32 px as hardware runs 2 and 3 measured, depth and stencil tests) into a 960x544 frame buffer
 * and texture targets. MSAA targets keep 2 or 4 samples per pixel, each
 * tested and blended on its own, and are averaged when the scene ends.
 *
 * DXT textures are decoded, and mip levels laid out, chosen and blended,
 * as the Vita does it (probed on hardware before runs 37 and 39).
 *
 * It checks the test pack's own expectations (which pixel should hold
 * what), not the hardware: shaders are modelled by hand (vgx2d_v/f and
 * vita2d's color_v/f), and the real GPU's rounding and fill rules may
 * differ by a little. Only the Vita run decides.
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include "vgx_internal.h"
#include "vgx_test.h"

/* ------------------------------------------------------------ programs */

struct SceGxmProgramParameter {
	SceGxmParameterCategory category;
	SceGxmParameterType type;
	unsigned int comps, array, resource, container;
	const char *name;
};

enum { SH_2D_V = 1, SH_2D_F, SH_COLOR_V, SH_COLOR_F, SH_TEX_V, SH_TEX_F };

struct SceGxmProgram {
	unsigned int defaultBytes;
	unsigned int count;
	const SceGxmProgramParameter *params;
	int kind;
};

static const SceGxmProgramParameter p2dV[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 2, 1, 0, 0, "aPosition" },
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 2, 1, 4, 0, "aTexcoord" },
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 8, 0, "aColor" },
	{ SCE_GXM_PARAMETER_CATEGORY_UNIFORM, SCE_GXM_PARAMETER_TYPE_F32, 4, 4, 0, 14, "uProj" },
};
static const SceGxmProgramParameter p2dF[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_SAMPLER, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 0, 0, "uTex" },
};
static const SceGxmProgramParameter pColV[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 3, 1, 0, 0, "aPosition" },
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 4, 0, "aColor" },
	{ SCE_GXM_PARAMETER_CATEGORY_UNIFORM, SCE_GXM_PARAMETER_TYPE_F32, 4, 4, 0, 14, "wvp" },
};
static const SceGxmProgramParameter pTexV[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 3, 1, 0, 0, "aPosition" },
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 2, 1, 4, 0, "aTexcoord" },
	{ SCE_GXM_PARAMETER_CATEGORY_UNIFORM, SCE_GXM_PARAMETER_TYPE_F32, 4, 4, 0, 14, "wvp" },
};
static const SceGxmProgramParameter pTexF[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_SAMPLER, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 0, 0, "tex" },
	{ SCE_GXM_PARAMETER_CATEGORY_UNIFORM, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 0, 14, "uTintColor" },
};
const SceGxmProgram texture_v_gxp[1] = { { 64, 3, pTexV, SH_TEX_V } };
const SceGxmProgram texture_tint_f_gxp[1] = { { 16, 2, pTexF, SH_TEX_F } };
const SceGxmProgram vgx2d_v_gxp[1] = { { 64, 4, p2dV, SH_2D_V } };
const SceGxmProgram vgx2d_f_gxp[1] = { { 0, 1, p2dF, SH_2D_F } };
const SceGxmProgram color_v_gxp[1] = { { 64, 3, pColV, SH_COLOR_V } };
const SceGxmProgram color_f_gxp[1] = { { 0, 0, NULL, SH_COLOR_F } };

unsigned int sceGxmProgramGetDefaultUniformBufferSize(const SceGxmProgram *p) { return p->defaultBytes; }
unsigned int sceGxmProgramGetParameterCount(const SceGxmProgram *p) { return p->count; }
const SceGxmProgramParameter *sceGxmProgramGetParameter(const SceGxmProgram *p, unsigned int i) { return i < p->count ? &p->params[i] : NULL; }
const SceGxmProgramParameter *sceGxmProgramFindParameterByName(const SceGxmProgram *p, const char *n)
{
	for (unsigned int i = 0; i < p->count; i++)
		if (strcmp(p->params[i].name, n) == 0)
			return &p->params[i];
	return NULL;
}
SceGxmParameterCategory sceGxmProgramParameterGetCategory(const SceGxmProgramParameter *p) { return p->category; }
SceGxmParameterType sceGxmProgramParameterGetType(const SceGxmProgramParameter *p) { return p->type; }
unsigned int sceGxmProgramParameterGetComponentCount(const SceGxmProgramParameter *p) { return p->comps; }
unsigned int sceGxmProgramParameterGetArraySize(const SceGxmProgramParameter *p) { return p->array; }
unsigned int sceGxmProgramParameterGetResourceIndex(const SceGxmProgramParameter *p) { return p->resource; }
unsigned int sceGxmProgramParameterGetContainerIndex(const SceGxmProgramParameter *p) { return p->container; }
int sceGxmSetUniformDataF(void *buf, const SceGxmProgramParameter *p, unsigned int off,
                          unsigned int count, const float *v)
{
	for (unsigned int i = 0; i < count; i++)
		((float *)buf)[p->resource + off + i] = v[i];
	return 0;
}

static const SceGxmProgram *g_registered[64];

int vgxShaderRegister(const SceGxmProgram *p, SceGxmShaderPatcherId *id)
{
	for (unsigned int i = 1; i < 64; i++)
		if (!g_registered[i]) {
			g_registered[i] = p;
			*id = (SceGxmShaderPatcherId)(uintptr_t)i;
			return 0;
		}
	return -1;
}

void vgxShaderUnregister(SceGxmShaderPatcherId id)
{
	g_registered[(uintptr_t)id] = NULL;
}

struct SceGxmVertexProgram {
	const SceGxmProgram *gxp;
	unsigned int attrCount;
	SceGxmVertexAttribute attrs[VGX_MAX_ATTRIBS];
	unsigned int strides[VGX_MAX_STREAMS];
};

struct SceGxmFragmentProgram {
	const SceGxmProgram *gxp;
	int blended;
	SceGxmBlendInfo blend;
	SceGxmMultisampleMode multisample;
};

int sceGxmShaderPatcherCreateVertexProgram(SceGxmShaderPatcher *sp, SceGxmShaderPatcherId id,
	const SceGxmVertexAttribute *a, unsigned int ac, const SceGxmVertexStream *s, unsigned int sc,
	SceGxmVertexProgram **out)
{
	(void)sp;
	SceGxmVertexProgram *vp = calloc(1, sizeof(*vp));
	vp->gxp = g_registered[(uintptr_t)id];
	vp->attrCount = ac;
	memcpy(vp->attrs, a, ac * sizeof(*a));
	for (unsigned int i = 0; i < sc; i++)
		vp->strides[i] = s[i].stride;
	*out = vp;
	return 0;
}

int sceGxmShaderPatcherCreateFragmentProgram(SceGxmShaderPatcher *sp, SceGxmShaderPatcherId id,
	SceGxmOutputRegisterFormat f, SceGxmMultisampleMode m, const SceGxmBlendInfo *b,
	const SceGxmProgram *v, SceGxmFragmentProgram **out)
{
	(void)sp; (void)f; (void)v;
	SceGxmFragmentProgram *fp = calloc(1, sizeof(*fp));
	fp->gxp = g_registered[(uintptr_t)id];
	fp->multisample = m;
	if (b) {
		fp->blended = 1;
		fp->blend = *b;
	}
	*out = fp;
	return 0;
}

int sceGxmShaderPatcherReleaseVertexProgram(SceGxmShaderPatcher *sp, SceGxmVertexProgram *p) { (void)sp; free(p); return 0; }
int sceGxmShaderPatcherReleaseFragmentProgram(SceGxmShaderPatcher *sp, SceGxmFragmentProgram *p) { (void)sp; free(p); return 0; }

/* ------------------------------------------------------------ textures */

#define TEX_INFO 1100

/* Size and stride by data pointer, recorded at init. */
/* stride 0: in the Vita's swizzled order; blockBytes 4 for RGBA8 texels,
 * 1 and 2 for P8 and P4, 3 for RGB565 (linear only), 8, 16 and 17 for DXT1, DXT3 and DXT5 blocks. */
static struct { const void *data; unsigned int w, h, stride, blockBytes; } g_texInfo[TEX_INFO];

static void tex_record(const void *d, unsigned int w, unsigned int h, unsigned int stride, unsigned int blockBytes)
{
	for (int i = 0; i < TEX_INFO; i++)
		if (!g_texInfo[i].data || g_texInfo[i].data == d) {
			g_texInfo[i].data = d;
			g_texInfo[i].w = w;
			g_texInfo[i].h = h;
			g_texInfo[i].stride = stride;
			g_texInfo[i].blockBytes = blockBytes;
			return;
		}
}

static int tex_init(SceGxmTexture *t, const void *d, unsigned int w, unsigned int h, unsigned int stride, unsigned int blockBytes, unsigned int mips)
{
	memset(t, 0, sizeof(*t));
	t->generic.mip_count = (mips - 1) & 15;
	t->generic.lod_bias = 31;
	memcpy((uint8_t *)t + 8, &d, sizeof(d));
	tex_record(d, w, h, stride, blockBytes);
	return 0;
}

int sceGxmTextureInitLinear(SceGxmTexture *t, const void *d, SceGxmTextureFormat f, unsigned int w, unsigned int h, unsigned int m)
{
	unsigned int base = (unsigned int)f & 0x9F000000u, across = (w + 7) & ~7u;
	return base == SCE_GXM_TEXTURE_BASE_FORMAT_P8 ? tex_init(t, d, w, h, across, 1, m)
	     : base == SCE_GXM_TEXTURE_BASE_FORMAT_U5U6U5 ? tex_init(t, d, w, h, across * 2, 3, m)
	     : base == SCE_GXM_TEXTURE_BASE_FORMAT_P4 ? tex_init(t, d, w, h, across / 2, 2, m)
	     : tex_init(t, d, w, h, across * 4, 4, m);
}
/* Palettes by number; the number is kept in the texture's control word 1. */
static const uint32_t *g_palettes[256];
static unsigned int g_paletteCount;
int sceGxmTextureSetPalette(SceGxmTexture *t, const void *p)
{
	unsigned int i = 0;
	while (i < g_paletteCount && g_palettes[i] != p)
		i++;
	if (i == 256)
		return -1;
	if (i == g_paletteCount)
		g_palettes[g_paletteCount++] = p;
	memcpy((uint8_t *)t + 4, &i, 4);
	return 0;
}
/* Swizzled: RGBA8, palettes and DXT. */
int sceGxmTextureInitSwizzled(SceGxmTexture *t, const void *d, SceGxmTextureFormat f, unsigned int w, unsigned int h, unsigned int m)
{
	unsigned int base = (unsigned int)f & 0x9F000000u;
	if (base == SCE_GXM_TEXTURE_BASE_FORMAT_U8U8U8U8)
		return tex_init(t, d, w, h, 0, 4, m);
	if (base == SCE_GXM_TEXTURE_BASE_FORMAT_P8 || base == SCE_GXM_TEXTURE_BASE_FORMAT_P4)
		return tex_init(t, d, w, h, 0, base == SCE_GXM_TEXTURE_BASE_FORMAT_P8 ? 1 : 2, m);
	if (base < SCE_GXM_TEXTURE_BASE_FORMAT_UBC1 || base > SCE_GXM_TEXTURE_BASE_FORMAT_UBC3)
		return -1;
	return tex_init(t, d, w, h, 0, base == SCE_GXM_TEXTURE_BASE_FORMAT_UBC1 ? 8 : base == SCE_GXM_TEXTURE_BASE_FORMAT_UBC2 ? 16 : 17, m);
}
int sceGxmTextureInitSwizzledArbitrary(SceGxmTexture *t, const void *d, SceGxmTextureFormat f, unsigned int w, unsigned int h, unsigned int m)
{ return sceGxmTextureInitSwizzled(t, d, f, w, h, m); }
int sceGxmTextureSetMinFilter(SceGxmTexture *t, SceGxmTextureFilter f) { t->generic.min_filter = f; return 0; }
int sceGxmTextureSetMagFilter(SceGxmTexture *t, SceGxmTextureFilter f) { (void)t; (void)f; return 0; }
int sceGxmTextureSetMipFilter(SceGxmTexture *t, SceGxmTextureMipFilter f) { t->generic.mip_filter = f != 0; return 0; }
int sceGxmTextureSetLodBias(SceGxmTexture *t, unsigned int b) { t->generic.lod_bias = b & 63; return 0; }
int sceGxmTextureSetUAddrMode(SceGxmTexture *t, SceGxmTextureAddrMode m) { t->generic.uaddr_mode = m; return 0; }
int sceGxmTextureSetVAddrMode(SceGxmTexture *t, SceGxmTextureAddrMode m) { t->generic.vaddr_mode = m; return 0; }

/* ------------------------------------------------------------ core */

#define FB_W VGX_SCREEN_WIDTH
#define FB_H VGX_SCREEN_HEIGHT

static vgxRenderTarget g_screenT;
static uint8_t g_screenPix[2][FB_W * FB_H * 4];
static unsigned int g_back;
static int g_haveFrame;
static vgxRenderTarget *g_cur;
static uint8_t *g_curPix;
static unsigned int g_curStride; /* bytes */
/* With MSAA and on RGB565 targets, draws go to g_sample instead of
 * g_curPix, FB_W * 4 bytes per row; one plane per sample. */
static int g_samples = 1, g_viaSample;
static uint8_t g_sample[4][FB_W * FB_H * 4];
static int g_inFrame;
static void clear_depth_stencil(float depth);
static int is_565(void);
static void samples_load(void);
static void samples_resolve(void);
static uint8_t *g_pool;
static size_t g_poolSize, g_poolUsed;
static vgxRenderTarget *g_offscreen[8];

static int g_ctx_dummy, g_patcher_dummy;
SceGxmContext *vgxi_Context(void) { return (SceGxmContext *)&g_ctx_dummy; }
SceGxmContext *vgxGetContext(void) { vgxi_FlushPending(); vgxi_StateInvalidate(); return vgxi_Context(); }
SceGxmShaderPatcher *vgxGetShaderPatcher(void) { return (SceGxmShaderPatcher *)&g_patcher_dummy; }
void vgxFinish(void) {}
void vgxSetVsync(int enable) { (void)enable; }
#ifndef SIM_REAL_MEM /* else src/vgx_mem.c on memblocks.c */
void *vgxAlloc(vgxMemType type, size_t size) { (void)type; return calloc(1, size); }
void vgxFree(void *p) { free(p); }
void *vgxi_AllocMapped(vgxMemType type, size_t size, int attribs) { (void)type; (void)attribs; return calloc(1, size); }
#endif

void vgxInitParamsDefault(vgxInitParams *p)
{
	memset(p, 0, sizeof(*p));
	p->vsync = 1;
	p->frameMemSize = 1024 * 1024;
}

int vgxInit(const vgxInitParams *params)
{
	g_poolSize = params && params->frameMemSize ? params->frameMemSize : 1024 * 1024;
	g_pool = malloc(g_poolSize);
	g_screenT.width = FB_W;
	g_screenT.height = FB_H;
	g_screenT.isDisplay = 1;
	g_screenT.hasDepth = 1;
	g_screenT.multisample = params ? params->multisample : SCE_GXM_MULTISAMPLE_NONE;
	return vgxi_DrawInit();
}

void vgxFini(void)
{
	vgxi_DrawFini();
	free(g_pool);
}

vgxRenderTarget *vgxGetScreen(void) { return &g_screenT; }
unsigned int vgxRenderTargetGetWidth(const vgxRenderTarget *t) { return t ? t->width : 0; }
unsigned int vgxRenderTargetGetHeight(const vgxRenderTarget *t) { return t ? t->height : 0; }

void vgxRenderTargetSetClear(vgxRenderTarget *t, unsigned int flags, uint32_t color, float depth)
{
	t->clearFlags = flags;
	t->clearColor = color;
	t->clearDepth = depth;
}

int vgxRenderTargetCreateFromTexture(vgxRenderTarget **out, vgxTexture *tex, unsigned int flags)
{
	if (((flags & VGX_TARGET_MSAA_2X) && (flags & VGX_TARGET_MSAA_4X)) || tex->palette ||
	    tex->layout != VGX_TEX_LINEAR || tex->bytesPerTexel < 2)
		return -1;
	vgxRenderTarget *t = calloc(1, sizeof(*t));
	t->multisample = flags & VGX_TARGET_MSAA_4X ? SCE_GXM_MULTISAMPLE_4X
	               : flags & VGX_TARGET_MSAA_2X ? SCE_GXM_MULTISAMPLE_2X : SCE_GXM_MULTISAMPLE_NONE;
	t->width = tex->width;
	t->height = tex->height;
	t->texture = tex;
	t->hasDepth = (flags & VGX_TARGET_DEPTH) != 0;
	t->clearFlags = VGX_CLEAR_ALL;
	t->clearDepth = 1.0f;
	for (int i = 0; i < 8; i++)
		if (!g_offscreen[i]) {
			g_offscreen[i] = t;
			break;
		}
	*out = t;
	return 0;
}

void vgxRenderTargetDelete(vgxRenderTarget *t)
{
	if (!t || t == &g_screenT)
		return;
	for (int i = 0; i < 8; i++)
		if (g_offscreen[i] == t)
			g_offscreen[i] = NULL;
	free(t);
}

int vgxFrameBegin(void)
{
	g_inFrame = 1;
	g_poolUsed = 0;
	return 0;
}

static int g_screenDrawn;
static uint32_t g_frameCount;
uint32_t vgxGetFrameCount(void) { return g_frameCount; }

static void end_scene(void)
{
	if (!g_cur)
		return;
	vgxi_FlushPending();
	vgxi_StateEndScene();
	if (g_viaSample)
		samples_resolve();
	g_screenDrawn |= g_cur->isDisplay;
	g_cur = NULL;
}

int vgxFrameDrawOn(vgxRenderTarget *t)
{
	if (!g_inFrame || !t)
		return -1;
	if (t == g_cur)
		return 0;
	end_scene();
	g_cur = t;
	if (t->isDisplay) {
		g_curPix = g_screenPix[g_back];
		g_curStride = FB_W * 4;
	} else {
		g_curPix = t->texture->data;
		g_curStride = t->texture->stride;
	}
	g_samples = 1 << t->multisample;
	g_viaSample = g_samples > 1 || is_565();
	if (g_viaSample)
		samples_load();
	if (t->clearFlags & VGX_CLEAR_COLOR) {
		uint8_t c[4] = { t->clearColor >> 24, t->clearColor >> 16, t->clearColor >> 8, t->clearColor };
		for (int k = 0; k < g_samples; k++) {
			uint8_t *pix = g_viaSample ? g_sample[k] : g_curPix;
			unsigned int stride = g_viaSample ? FB_W * 4 : g_curStride;
			for (unsigned int y = 0; y < t->height; y++)
				for (unsigned int x = 0; x < t->width; x++)
					memcpy(pix + y * stride + x * 4, c, 4);
		}
	}
	clear_depth_stencil(t->hasDepth ? t->clearDepth : 1.0f);
	vgxi_StateBeginScene(t);
	return 0;
}

void vgxFrameEnd(void)
{
	end_scene();
	if (g_screenDrawn) {
		g_back ^= 1;
		g_haveFrame = 1;
		g_screenDrawn = 0;
		g_frameCount++;
	}
	g_inFrame = 0;
}

void *vgxFrameAlloc(size_t size, size_t align)
{
	if (!g_inFrame || size == 0)
		return NULL;
	vgxi_FlushPending();
	size_t start = (g_poolUsed + align - 1) & ~(align - 1);
	if (start + size > g_poolSize)
		return NULL;
	g_poolUsed = start + size;
	return g_pool + start;
}

void *vgxi_FrameReserve(size_t align, size_t *avail)
{
	*avail = 0;
	if (!g_inFrame)
		return NULL;
	size_t start = (g_poolUsed + align - 1) & ~(align - 1);
	if (start >= g_poolSize)
		return NULL;
	*avail = g_poolSize - start;
	return g_pool + start;
}

void vgxi_FrameCommit(const void *end)
{
	const uint8_t *e = end;
	if (e >= g_pool + g_poolUsed && e <= g_pool + g_poolSize)
		g_poolUsed = (size_t)(e - g_pool);
}

/* ------------------------------------------------------------ GPU */

static struct {
	const SceGxmVertexProgram *vp;
	const SceGxmFragmentProgram *fp;
	const void *stream[VGX_MAX_STREAMS];
	SceGxmTexture tex[VGX_MAX_TEXTURE_UNITS];
	float vx0, vxs, vy0, vys, vz0, vzs;
	int clip;
	unsigned int cx0, cy0, cx1, cy1;
	float vub[64];
	/* Depth and stencil state, front and back faces. */
	struct {
		SceGxmDepthFunc depthFunc;
		int depthWrite;
		SceGxmStencilFunc func;
		SceGxmStencilOp fail, depthFail, depthPass;
		uint8_t ref, compareMask, writeMask;
	} side[2];
	int twoSided;
} gpu;

/* Of the open scene's target; cleared when the scene begins, as GXM does
 * from the surface's background values. */
static float g_depth[4][FB_W * FB_H];
static uint8_t g_stencil[4][FB_W * FB_H];

void sceGxmSetVertexProgram(SceGxmContext *c, const SceGxmVertexProgram *p) { (void)c; gpu.vp = p; }
void sceGxmSetFragmentProgram(SceGxmContext *c, const SceGxmFragmentProgram *p) { (void)c; gpu.fp = p; }
int sceGxmSetVertexStream(SceGxmContext *c, unsigned int i, const void *d) { (void)c; gpu.stream[i] = d; return 0; }
int sceGxmSetFragmentTexture(SceGxmContext *c, unsigned int i, const SceGxmTexture *t) { (void)c; gpu.tex[i] = *t; return 0; }
int sceGxmReserveVertexDefaultUniformBuffer(SceGxmContext *c, void **b) { (void)c; *b = gpu.vub; return 0; }
static float g_fub[64];
int sceGxmReserveFragmentDefaultUniformBuffer(SceGxmContext *c, void **b) { (void)c; *b = g_fub; return 0; }
void sceGxmSetFrontPolygonMode(SceGxmContext *c, SceGxmPolygonMode m) { (void)c; (void)m; }
void sceGxmSetBackPolygonMode(SceGxmContext *c, SceGxmPolygonMode m) { (void)c; (void)m; }
void sceGxmSetCullMode(SceGxmContext *c, SceGxmCullMode m) { (void)c; (void)m; }
void sceGxmSetFrontDepthFunc(SceGxmContext *c, SceGxmDepthFunc f) { (void)c; gpu.side[0].depthFunc = f; }
void sceGxmSetBackDepthFunc(SceGxmContext *c, SceGxmDepthFunc f) { (void)c; gpu.side[1].depthFunc = f; }
void sceGxmSetFrontDepthWriteEnable(SceGxmContext *c, SceGxmDepthWriteMode m) { (void)c; gpu.side[0].depthWrite = m == SCE_GXM_DEPTH_WRITE_ENABLED; }
void sceGxmSetBackDepthWriteEnable(SceGxmContext *c, SceGxmDepthWriteMode m) { (void)c; gpu.side[1].depthWrite = m == SCE_GXM_DEPTH_WRITE_ENABLED; }
void sceGxmSetTwoSidedEnable(SceGxmContext *c, SceGxmTwoSidedMode m) { (void)c; gpu.twoSided = m == SCE_GXM_TWO_SIDED_ENABLED; }
static void set_stencil(int side, SceGxmStencilFunc f, SceGxmStencilOp sf, SceGxmStencilOp df, SceGxmStencilOp dp, unsigned char cm, unsigned char wm)
{
	gpu.side[side].func = f;
	gpu.side[side].fail = sf;
	gpu.side[side].depthFail = df;
	gpu.side[side].depthPass = dp;
	gpu.side[side].compareMask = cm;
	gpu.side[side].writeMask = wm;
}
void sceGxmSetFrontStencilFunc(SceGxmContext *c, SceGxmStencilFunc f, SceGxmStencilOp sf, SceGxmStencilOp df, SceGxmStencilOp dp, unsigned char cm, unsigned char wm)
{ (void)c; set_stencil(0, f, sf, df, dp, cm, wm); }
void sceGxmSetBackStencilFunc(SceGxmContext *c, SceGxmStencilFunc f, SceGxmStencilOp sf, SceGxmStencilOp df, SceGxmStencilOp dp, unsigned char cm, unsigned char wm)
{ (void)c; set_stencil(1, f, sf, df, dp, cm, wm); }
void sceGxmSetFrontStencilRef(SceGxmContext *c, unsigned int r) { (void)c; gpu.side[0].ref = (uint8_t)r; }
void sceGxmSetBackStencilRef(SceGxmContext *c, unsigned int r) { (void)c; gpu.side[1].ref = (uint8_t)r; }
void sceGxmSetViewportEnable(SceGxmContext *c, SceGxmViewportMode m) { (void)c; (void)m; }
void sceGxmSetViewport(SceGxmContext *c, float xo, float xs, float yo, float ys, float zo, float zs)
{
	(void)c;
	gpu.vx0 = xo; gpu.vxs = xs; gpu.vy0 = yo; gpu.vys = ys; gpu.vz0 = zo; gpu.vzs = zs;
}
void sceGxmSetRegionClip(SceGxmContext *c, SceGxmRegionClipMode m, unsigned int x0, unsigned int y0, unsigned int x1, unsigned int y1)
{
	(void)c;
	gpu.clip = m == SCE_GXM_REGION_CLIP_OUTSIDE;
	/* Rounded outward to the 32 px grid (hardware runs 2 and 3). */
	gpu.cx0 = x0 & ~31u;
	gpu.cy0 = y0 & ~31u;
	gpu.cx1 = (x1 | 31u) + 1;
	gpu.cy1 = (y1 | 31u) + 1;
}

static void clear_depth_stencil(float depth)
{
	for (int k = 0; k < g_samples; k++)
		for (unsigned int y = 0; y < g_cur->height; y++) {
			for (unsigned int x = 0; x < g_cur->width; x++)
				g_depth[k][y * FB_W + x] = depth;
			memset(g_stencil[k] + y * FB_W, 0, g_cur->width);
		}
}

static int is_565(void)
{
	return g_cur->texture && g_cur->texture->format == SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB;
}

/* Every sample starts as the pixel that was there. */
static void samples_load(void)
{
	for (unsigned int y = 0; y < g_cur->height; y++)
		for (unsigned int x = 0; x < g_cur->width; x++) {
			uint8_t c[4];
			if (is_565()) {
				uint16_t v;
				memcpy(&v, g_curPix + y * g_curStride + x * 2, 2);
				c[0] = (uint8_t)((v >> 11) * 255 / 31);
				c[1] = (uint8_t)((v >> 5 & 63) * 255 / 63);
				c[2] = (uint8_t)((v & 31) * 255 / 31);
				c[3] = 255;
			} else {
				memcpy(c, g_curPix + y * g_curStride + x * 4, 4);
			}
			for (int k = 0; k < g_samples; k++)
				memcpy(g_sample[k] + (y * FB_W + x) * 4, c, 4);
		}
}

static void samples_resolve(void)
{
	for (unsigned int y = 0; y < g_cur->height; y++)
		for (unsigned int x = 0; x < g_cur->width; x++) {
			unsigned int c[4] = { 0 };
			for (int k = 0; k < g_samples; k++)
				for (int i = 0; i < 4; i++)
					c[i] += g_sample[k][(y * FB_W + x) * 4 + i];
			for (int i = 0; i < 4; i++)
				c[i] = (c[i] + g_samples / 2) / g_samples;
			if (is_565()) {
				uint16_t v = (uint16_t)((c[0] * 31 + 127) / 255 << 11 | (c[1] * 63 + 127) / 255 << 5 | (c[2] * 31 + 127) / 255);
				memcpy(g_curPix + y * g_curStride + x * 2, &v, 2);
			} else {
				for (int i = 0; i < 4; i++)
					g_curPix[y * g_curStride + x * 4 + i] = (uint8_t)c[i];
			}
		}
}

/* a func b, for the depth and stencil functions (same order in both). */
static int compare(unsigned int func, float a, float b)
{
	switch (func) {
	case 0: return 0;
	case 1: return a < b;
	case 2: return a == b;
	case 3: return a <= b;
	case 4: return a > b;
	case 5: return a != b;
	case 6: return a >= b;
	default: return 1;
	}
}

static unsigned int stencil_op(SceGxmStencilOp op, unsigned int v, unsigned int ref)
{
	switch (op) {
	case SCE_GXM_STENCIL_OP_ZERO: return 0;
	case SCE_GXM_STENCIL_OP_REPLACE: return ref;
	case SCE_GXM_STENCIL_OP_INCR: return v < 255 ? v + 1 : 255;
	case SCE_GXM_STENCIL_OP_DECR: return v > 0 ? v - 1 : 0;
	case SCE_GXM_STENCIL_OP_INVERT: return ~v & 0xFF;
	case SCE_GXM_STENCIL_OP_INCR_WRAP: return (v + 1) & 0xFF;
	case SCE_GXM_STENCIL_OP_DECR_WRAP: return (v - 1) & 0xFF;
	default: return v;
	}
}

/* Stencil then depth test of one sample, with their writes. 1 to draw it.
 * face is 0 for GXM's front (clockwise in NDC, hardware run 35), 1 for
 * back; GXM uses the front state for both unless two-sided mode is on. */
static int depth_stencil(int face, int sample, int x, int y, float z)
{
	float *depth = g_depth[sample];
	uint8_t *stencil = g_stencil[sample];
	int i = y * FB_W + x;
	int k = gpu.twoSided ? face : 0;
	uint8_t cm = gpu.side[k].compareMask, wm = gpu.side[k].writeMask, ref = gpu.side[k].ref;
	int pass = compare((unsigned int)gpu.side[k].func >> 25, ref & cm, stencil[i] & cm);
	SceGxmStencilOp op = gpu.side[k].fail;
	if (pass) {
		pass = compare((unsigned int)gpu.side[k].depthFunc >> 22, z, depth[i]);
		op = pass ? gpu.side[k].depthPass : gpu.side[k].depthFail;
	}
	if (pass && gpu.side[k].depthWrite)
		depth[i] = z;
	stencil[i] = (uint8_t)((stencil[i] & ~wm) | (stencil_op(op, stencil[i], ref) & wm));
	return pass;
}

typedef struct { float x, y, z, u, v, c[4], q; } Vary; /* q: 1 / w */

static float attr_comp(const uint8_t *p, SceGxmAttributeFormat f, int i)
{
	if (f == SCE_GXM_ATTRIBUTE_FORMAT_U8N)
		return p[i] / 255.0f;
	float v;
	memcpy(&v, p + i * 4, 4);
	return v;
}

static void run_vertex(unsigned int index, Vary *out)
{
	const SceGxmVertexProgram *vp = gpu.vp;
	float reg[16] = { 0 };
	for (unsigned int a = 0; a < vp->attrCount; a++) {
		const SceGxmVertexAttribute *at = &vp->attrs[a];
		const uint8_t *base = (const uint8_t *)gpu.stream[at->streamIndex] +
			(size_t)index * vp->strides[at->streamIndex] + at->offset;
		for (int i = 0; i < at->componentCount; i++)
			reg[at->regIndex + i] = attr_comp(base, at->format, i);
	}
	const float *m = gpu.vub; /* column-major, mul(v, M) as GL M * v */
	float px = reg[0], py = reg[1], pz = vp->gxp->kind != SH_2D_V ? reg[2] : 0.0f;
	float cx = m[0] * px + m[4] * py + m[8] * pz + m[12];
	float cy = m[1] * px + m[5] * py + m[9] * pz + m[13];
	float cz = m[2] * px + m[6] * py + m[10] * pz + m[14];
	float cw = m[3] * px + m[7] * py + m[11] * pz + m[15];
	out->x = gpu.vx0 + gpu.vxs * cx / cw;
	out->y = gpu.vy0 + gpu.vys * cy / cw;
	out->z = gpu.vz0 + gpu.vzs * cz / cw;
	out->q = 1.0f / cw;
	if (vp->gxp->kind == SH_2D_V) {
		out->u = reg[4];
		out->v = reg[5];
		memcpy(out->c, reg + 8, 16);
	} else if (vp->gxp->kind == SH_TEX_V) {
		out->u = reg[4];
		out->v = reg[5];
		out->c[0] = out->c[1] = out->c[2] = out->c[3] = 1;
	} else {
		out->u = out->v = 0;
		memcpy(out->c, reg + 4, 16);
	}
}

/* Morton order with y in bit 0; the longer side's extra bits end up above
 * all others. w and h are powers of two. */
static unsigned int morton(unsigned int x, unsigned int y, unsigned int w, unsigned int h)
{
	unsigned int m = w < h ? w : h, i = 0;
	for (unsigned int bit = 0; 1u << bit < m; bit++)
		i |= ((y >> bit & 1) | (x >> bit & 1) << 1) << (2 * bit);
	return i + (w > h ? x / m : y / m) * m * m;
}

static unsigned int pow2_up(unsigned int v)
{
	unsigned int p = 1;
	while (p < v)
		p *= 2;
	return p;
}

/* One texel of a DXT texture as the Vita decodes it (probed on hardware):
 * blocks in Morton order with y in bit 0, sizes rounded up to powers of
 * two, and DXT1's three-color mode in every format. */
static void dxt_texel(const uint8_t *d, unsigned int w, unsigned int h, unsigned int kind, int x, int y, float out[4])
{
	unsigned int i = morton((unsigned int)x / 4, (unsigned int)y / 4, pow2_up((w + 3) / 4), pow2_up((h + 3) / 4));
	const uint8_t *b = d + (size_t)i * (kind == 8 ? 8 : 16);
	unsigned int k = (unsigned int)(y & 3) * 4 + (unsigned int)(x & 3);
	out[3] = 1;
	if (kind == 16) {
		out[3] = (float)(b[k / 2] >> (k & 1) * 4 & 15) / 15.0f;
	} else if (kind == 17) {
		uint64_t bits = 0;
		for (int n = 0; n < 6; n++)
			bits |= (uint64_t)b[2 + n] << (8 * n);
		int c = (int)(bits >> 3 * k & 7), a0 = b[0], a1 = b[1];
		int a = c == 0 ? a0 : c == 1 ? a1 : a0 > a1 ? ((8 - c) * a0 + (c - 1) * a1) / 7
		      : c == 6 ? 0 : c == 7 ? 255 : ((6 - c) * a0 + (c - 1) * a1) / 5;
		out[3] = (float)a / 255.0f;
	}
	if (kind != 8)
		b += 8;
	unsigned int v[2] = { b[0] | (unsigned int)b[1] << 8, b[2] | (unsigned int)b[3] << 8 };
	int idx = b[4 + (k >> 2)] >> (k & 3) * 2 & 3;
	float c[2][3];
	for (int n = 0; n < 2; n++) {
		c[n][0] = (float)(v[n] >> 11) / 31.0f;
		c[n][1] = (float)(v[n] >> 5 & 63) / 63.0f;
		c[n][2] = (float)(v[n] & 31) / 31.0f;
	}
	int four = v[0] > v[1];
	for (int n = 0; n < 3; n++)
		out[n] = idx < 2 ? c[idx][n] : four ? (c[idx - 2][n] * 2 + c[3 - idx][n]) / 3
		       : idx == 2 ? (c[0][n] + c[1][n]) / 2 : 0;
	if (!four && idx == 3 && kind == 8)
		out[3] = 0;
}

static int wrap(int v, unsigned int n, unsigned int mode)
{
	if (mode == SCE_GXM_TEXTURE_ADDR_REPEAT)
		return ((v % (int)n) + (int)n) % (int)n;
	return v < 0 ? 0 : v >= (int)n ? (int)n - 1 : v;
}

/* A palette texel, i texels into the memory. */
static void palette_texel(const SceGxmTexture *t, const uint8_t *d, unsigned int kind, size_t i, float out[4])
{
	unsigned int p, v = kind == 1 ? d[i] : d[i / 2] >> (i & 1) * 4 & 15u;
	memcpy(&p, (const uint8_t *)t + 4, 4);
	for (int c = 0; c < 4; c++)
		out[c] = (float)(g_palettes[p][v] >> c * 8 & 255) / 255.0f;
}

static void texel(const uint8_t *d, unsigned int stride, int x, int y, float out[4])
{
	const uint8_t *p = d + (size_t)y * stride + (size_t)x * 4;
	for (int i = 0; i < 4; i++)
		out[i] = p[i] / 255.0f;
}

static void texel_565(const uint8_t *d, unsigned int stride, int x, int y, float out[4])
{
	uint16_t v;
	memcpy(&v, d + (size_t)y * stride + (size_t)x * 2, 2);
	out[0] = (float)(v >> 11) / 31.0f;
	out[1] = (float)(v >> 5 & 63) / 63.0f;
	out[2] = (float)(v & 31) / 31.0f;
	out[3] = 1;
}

/* The level's own size is halved and rounded down, but its place follows
 * from the texture's sizes rounded up to powers of two. */
static void level_sample(const SceGxmTexture *t, unsigned int level, int linear, float u, float v, float out[4])
{
	const uint8_t *d;
	memcpy(&d, (const uint8_t *)t + 8, sizeof(d));
	unsigned int w = 0, h = 0, stride = 0, kind = 0;
	for (int i = 0; i < TEX_INFO && g_texInfo[i].data; i++)
		if (g_texInfo[i].data == d) {
			w = g_texInfo[i].w; h = g_texInfo[i].h; stride = g_texInfo[i].stride; kind = g_texInfo[i].blockBytes;
		}
	for (unsigned int l = 0; l < level; l++) {
		unsigned int pw = pow2_up(w) >> l, ph = pow2_up(h) >> l;
		pw = pw ? pw : 1;
		ph = ph ? ph : 1;
		unsigned int n = (stride && pw < 8 ? 8 : pw) * ph;
		d += kind == 4 ? n * 4 : kind == 1 ? n : kind == 2 ? (n + 1) / 2
			: ((pw + 3) / 4) * ((ph + 3) / 4) * (kind == 8 ? 8 : 16);
	}
	w = w >> level ? w >> level : 1;
	h = h >> level ? h >> level : 1;
	if (stride)
		stride = ((w + 7) & ~7u) * 4;
	int palette = kind == 1 || kind == 2;

	float fx = u * w - (linear ? 0.5f : 0), fy = v * h - (linear ? 0.5f : 0);
	int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
	float ax = linear ? fx - x0 : 0, ay = linear ? fy - y0 : 0;
	out[0] = out[1] = out[2] = out[3] = 0;
	for (int k = 0; k < (linear ? 4 : 1); k++) {
		int x = wrap(x0 + (k & 1), w, t->generic.uaddr_mode), y = wrap(y0 + (k >> 1), h, t->generic.vaddr_mode);
		float s[4], f = (k & 1 ? ax : 1 - ax) * (k >> 1 ? ay : 1 - ay);
		if (palette)
			palette_texel(t, d, kind, stride ? (size_t)y * (stride / 4) + (size_t)x : morton(x, y, pow2_up(w), pow2_up(h)), s);
		else if (kind == 3)
			texel_565(d, stride / 2, x, y, s);
		else if (stride)
			texel(d, stride, x, y, s);
		else if (kind == 4)
			texel(d + morton(x, y, pow2_up(w), pow2_up(h)) * 4, 0, 0, 0, s);
		else
			dxt_texel(d, w, h, kind, x, y, s);
		for (int i = 0; i < 4; i++)
			out[i] += s[i] * f;
	}
}

/* The power of two the GPU takes a side for when it picks levels. */
static float lod_side(unsigned int v)
{
	unsigned int up = pow2_up(v);
	return (float)(v * 4 >= up * 3 ? up : up / 2);
}

/* ux..vy: change of u and v to the next pixel right and down. */
static void sample(const SceGxmTexture *t, float u, float v, float ux, float vx, float uy, float vy, float out[4])
{
	const void *d;
	unsigned int w = 0, h = 0, levels = (t->generic.mip_count + 1) & 15;
	memcpy(&d, (const uint8_t *)t + 8, sizeof(d));
	for (int i = 0; i < TEX_INFO && g_texInfo[i].data; i++)
		if (g_texInfo[i].data == d) {
			w = g_texInfo[i].w; h = g_texInfo[i].h;
		}
	if (!w) {
		out[0] = out[1] = out[2] = out[3] = 1;
		return;
	}
	if (levels < 2) {
		level_sample(t, 0, t->generic.mag_filter == SCE_GXM_TEXTURE_FILTER_LINEAR, u, v, out);
		return;
	}
	/* log2 as a straight line between whole levels, then the bias. */
	float sw = lod_side(w), sh = lod_side(h);
	float step = fmaxf(hypotf(ux * sw, vx * sh), hypotf(uy * sw, vy * sh));
	int e = 0;
	float level = -100;
	if (step > 0) {
		float m = frexpf(step, &e);
		level = (float)(e - 1) + m * 2 - 1;
	}
	level += ((float)t->generic.lod_bias - 31) / 8;
	unsigned int f = level > 0 ? t->generic.min_filter : t->generic.mag_filter;
	int linear = f == SCE_GXM_TEXTURE_FILTER_LINEAR || f == SCE_GXM_TEXTURE_FILTER_MIPMAP_LINEAR;
	level = level < 0 ? 0 : level > levels - 1 ? levels - 1 : level;
	if (!t->generic.mip_filter)
		level = floorf(level + 0.5f);
	unsigned int l = (unsigned int)level;
	float a = level - l, next[4];
	level_sample(t, l, linear, u, v, out);
	if (a > 0) {
		level_sample(t, l + 1, linear, u, v, next);
		for (int i = 0; i < 4; i++)
			out[i] = out[i] * (1 - a) + next[i] * a;
	}
}

static float factor(SceGxmBlendFactor f, const float s[4], const float d[4], int i)
{
	switch (f) {
	case SCE_GXM_BLEND_FACTOR_ZERO: return 0;
	case SCE_GXM_BLEND_FACTOR_ONE: return 1;
	case SCE_GXM_BLEND_FACTOR_SRC_ALPHA: return s[3];
	case SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA: return 1 - s[3];
	case SCE_GXM_BLEND_FACTOR_DST_COLOR: return d[i];
	case SCE_GXM_BLEND_FACTOR_DST_ALPHA: return d[3];
	default: return 1;
	}
}

/* Texture coordinates at a pixel, with perspective. */
static void uv_at(const Vary *a, const Vary *b, const Vary *c, float px, float py, float *u, float *v)
{
	float area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
	float w0 = ((b->x - px) * (c->y - py) - (b->y - py) * (c->x - px)) / area;
	float w1 = ((c->x - px) * (a->y - py) - (c->y - py) * (a->x - px)) / area;
	float w2 = 1.0f - w0 - w1;
	w0 *= a->q; w1 *= b->q; w2 *= c->q;
	*u = (a->u * w0 + b->u * w1 + c->u * w2) / (w0 + w1 + w2);
	*v = (a->v * w0 + b->v * w1 + c->v * w2) / (w0 + w1 + w2);
}

/* One sample or pixel: the shader's color over what is there. */
static void blend(uint8_t *p, const float col[4])
{
	float d[4];
	for (int i = 0; i < 4; i++)
		d[i] = p[i] / 255.0f;
	float r[4];
	if (gpu.fp->blended) {
		const SceGxmBlendInfo *bi = &gpu.fp->blend;
		for (int i = 0; i < 4; i++) {
			int alpha = i == 3;
			float sf = factor(alpha ? bi->alphaSrc : bi->colorSrc, col, d, i);
			float df = factor(alpha ? bi->alphaDst : bi->colorDst, col, d, i);
			r[i] = col[i] * sf + d[i] * df;
		}
	} else {
		memcpy(r, col, sizeof(r));
	}
	for (int i = 0; i < 4; i++) {
		float v = r[i] < 0 ? 0 : r[i] > 1 ? 1 : r[i];
		p[i] = (uint8_t)(v * 255.0f + 0.5f);
	}
}

static void shade(const Vary *a, const Vary *b, const Vary *c, float w0, float w1, float w2, int px, int py, unsigned int samples)
{
	float col[4], s[4];
	for (int i = 0; i < 4; i++)
		col[i] = a->c[i] * w0 + b->c[i] * w1 + c->c[i] * w2;
	if (gpu.fp->gxp->kind == SH_TEX_F)
		memcpy(col, g_fub, sizeof(col));
	if (gpu.fp->gxp->kind != SH_COLOR_F) {
		float u, v, ux, vx, uy, vy, x = px + 0.5f + 1.3e-4f, y = py + 0.5f + 2.9e-4f;
		uv_at(a, b, c, x, y, &u, &v);
		uv_at(a, b, c, x + 1, y, &ux, &vx);
		uv_at(a, b, c, x, y + 1, &uy, &vy);
		sample(&gpu.tex[0], u, v, ux - u, vx - v, uy - u, vy - v, s);
		for (int i = 0; i < 4; i++)
			col[i] *= s[i];
	}
	for (int k = 0; k < g_samples; k++)
		if (samples >> k & 1)
			blend(g_viaSample ? g_sample[k] + ((size_t)py * FB_W + (size_t)px) * 4
			                    : g_curPix + (size_t)py * g_curStride + (size_t)px * 4, col);
}

/* Where in a pixel the samples are: rotated grids. */
static const float kSamplePos[3][4][2] = {
	{ { 0.5f, 0.5f } },
	{ { 0.25f, 0.25f }, { 0.75f, 0.75f } },
	{ { 0.375f, 0.125f }, { 0.875f, 0.375f }, { 0.125f, 0.625f }, { 0.625f, 0.875f } },
};

static void raster(const Vary *a, const Vary *b, const Vary *c)
{
	float area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
	if (area == 0)
		return;
	float minx = fminf(a->x, fminf(b->x, c->x)), maxx = fmaxf(a->x, fmaxf(b->x, c->x));
	float miny = fminf(a->y, fminf(b->y, c->y)), maxy = fmaxf(a->y, fmaxf(b->y, c->y));
	int x0 = (int)floorf(minx), x1 = (int)ceilf(maxx), y0 = (int)floorf(miny), y1 = (int)ceilf(maxy);
	int W = (int)g_cur->width, H = (int)g_cur->height;
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > W) x1 = W;
	if (y1 > H) y1 = H;
	if (gpu.clip) {
		if (x0 < (int)gpu.cx0) x0 = gpu.cx0;
		if (y0 < (int)gpu.cy0) y0 = gpu.cy0;
		if (x1 > (int)gpu.cx1) x1 = gpu.cx1;
		if (y1 > (int)gpu.cy1) y1 = gpu.cy1;
	}
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++) {
			/* Pixel centres, nudged by a hair so a pixel on an edge
			 * shared by two triangles is drawn by exactly one. */
			unsigned int hit = 0;
			for (int k = 0; k < g_samples; k++) {
				const float *at = kSamplePos[g_cur->multisample][k];
				float sx = x + at[0] + 1.3e-4f, sy = y + at[1] + 2.9e-4f;
				float w0 = ((b->x - sx) * (c->y - sy) - (b->y - sy) * (c->x - sx)) / area;
				float w1 = ((c->x - sx) * (a->y - sy) - (c->y - sy) * (a->x - sx)) / area;
				float w2 = 1.0f - w0 - w1;
				if (w0 < 0 || w1 < 0 || w2 < 0)
					continue;
				if (depth_stencil(area < 0, k, x, y, a->z * w0 + b->z * w1 + c->z * w2))
					hit |= 1u << k;
			}
			if (!hit)
				continue;
			/* The shader runs once, for the middle of the pixel. */
			float px = x + 0.5f + 1.3e-4f, py = y + 0.5f + 2.9e-4f;
			float w0 = ((b->x - px) * (c->y - py) - (b->y - py) * (c->x - px)) / area;
			float w1 = ((c->x - px) * (a->y - py) - (c->y - py) * (a->x - px)) / area;
			shade(a, b, c, w0, w1, 1.0f - w0 - w1, x, y, hit);
		}
}

int sceGxmDraw(SceGxmContext *ctx, SceGxmPrimitiveType prim, SceGxmIndexFormat fmt,
               const void *indices, unsigned int count)
{
	(void)ctx;
	if (!g_cur || !gpu.vp || !gpu.fp)
		return -1;
	/* GXM needs the program made for the target's mode. */
	if (gpu.fp->multisample != g_cur->multisample) {
		printf("draw with a program for multisample mode %d on a target of mode %d\n",
			(int)gpu.fp->multisample, (int)g_cur->multisample);
		return -1;
	}
	unsigned int idx[3];
	Vary v[3];
	unsigned int step = prim == SCE_GXM_PRIMITIVE_TRIANGLES ? 3 : 1;
	for (unsigned int i = 0; i + 2 < count; i += step) {
		for (int k = 0; k < 3; k++)
			idx[k] = fmt == SCE_GXM_INDEX_FORMAT_U16 ? ((const uint16_t *)indices)[i + k]
			                                         : ((const uint32_t *)indices)[i + k];
		for (int k = 0; k < 3; k++)
			run_vertex(idx[k], &v[k]);
		raster(&v[0], &v[1], &v[2]);
	}
	return 0;
}

/* ------------------------------------------------------------ vgx_test */

int vgxTestBegin(const char *tag) { (void)tag; return 0; }
int vgxTestActive(void) { return 0; }
void vgxTestLog(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	putchar('\n');
}
void vgxTestFrame(void) {}
int vgxTestScreenshot(const char *name) { (void)name; return 0; }
int vgxTestGetLastFrame(void **data, unsigned int *width, unsigned int *height, unsigned int *stride)
{
	if (!g_haveFrame)
		return -1;
	*data = g_screenPix[g_back ^ 1];
	*width = FB_W;
	*height = FB_H;
	*stride = FB_W;
	return 0;
}

static int g_status = -1;
void vgxTestEnd(int status) { g_status = status; }

/* ------------------------------------------------------------ system */

int sceClibVsnprintf(char *buf, SceSize n, const char *fmt, va_list ap) { return vsnprintf(buf, n, fmt, ap); }
int sceClibSnprintf(char *buf, SceSize n, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int r = vsnprintf(buf, n, fmt, ap);
	va_end(ap);
	return r;
}
SceUID sceIoOpen(const char *f, int flags, SceMode m) { (void)f; (void)flags; (void)m; return -1; }
int sceIoWrite(SceUID fd, const void *d, SceSize n) { (void)fd; (void)d; (void)n; return 0; }
int sceIoClose(SceUID fd) { (void)fd; return 0; }
int sceIoMkdir(const char *d, SceMode m) { (void)d; (void)m; return 0; }
int sceIoRemove(const char *f) { (void)f; return 0; }
int sceCtrlSetSamplingMode(SceCtrlPadInputMode m) { (void)m; return 0; }
int sceCtrlPeekBufferPositive(int port, SceCtrlData *pad, int count)
{
	(void)port; (void)count;
	pad->buttons = SCE_CTRL_START;
	return 1;
}
SceUInt64 sceKernelGetProcessTimeWide(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (SceUInt64)t.tv_sec * 1000000 + (SceUInt64)t.tv_nsec / 1000;
}
int sceKernelDelayThread(SceUInt delay) { (void)delay; return 0; }
int sceKernelExitProcess(int res)
{
	(void)res;
	/* Optionally save the result screen as a PPM for a look. */
	const char *out = getenv("SIM2D_PPM");
	if (out && g_haveFrame) {
		FILE *f = fopen(out, "wb");
		if (f) {
			fprintf(f, "P6 %d %d 255\n", FB_W, FB_H);
			const uint8_t *p = g_screenPix[g_back ^ 1];
			for (int i = 0; i < FB_W * FB_H; i++)
				fwrite(p + i * 4, 1, 3, f);
			fclose(f);
		}
	}
	exit(g_status);
}
