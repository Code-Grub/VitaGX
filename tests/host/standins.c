/*
 * Stand-in GXM and vgx core functions for the host tests (see standins.h).
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "standins.h"

StandinCalls g;

/* STANDIN_REAL_CORE: the test links src/vgx_core.c, which has these. */
#ifndef STANDIN_REAL_CORE
static int g_context_dummy;
SceGxmContext *vgxi_Context(void) { return (SceGxmContext *)&g_context_dummy; }
SceGxmContext *vgxGetContext(void) { vgxi_FlushPending(); vgxi_StateInvalidate(); return vgxi_Context(); }
static int g_patcher_dummy;
SceGxmShaderPatcher *vgxGetShaderPatcher(void) { return (SceGxmShaderPatcher *)&g_patcher_dummy; }
void vgxFinish(void) {}
#endif
void *vgxAlloc(vgxMemType type, size_t size) { (void)type; g.allocSize = size; return calloc(1, size); }
void vgxFree(void *p) { free(p); }
void vgxi_MemFini(void) {}
void *vgxi_AllocMapped(vgxMemType type, size_t size, int attribs) { (void)type; (void)attribs; return calloc(1, size); }
#ifndef STANDIN_REAL_CORE
static unsigned int g_nextId = 1;
int vgxShaderRegister(const SceGxmProgram *p, SceGxmShaderPatcherId *id) { (void)p; *id = (SceGxmShaderPatcherId)(uintptr_t)g_nextId++; return 0; }
void vgxShaderUnregister(SceGxmShaderPatcherId id) { (void)id; }
#endif

int sceGxmShaderPatcherCreateVertexProgram(SceGxmShaderPatcher *sp, SceGxmShaderPatcherId id,
	const SceGxmVertexAttribute *a, unsigned int ac, const SceGxmVertexStream *s, unsigned int sc,
	SceGxmVertexProgram **out)
{
	(void)sp; (void)id; (void)a; (void)ac; (void)s; (void)sc;
	*out = malloc(16);
	return 0;
}
int sceGxmShaderPatcherCreateFragmentProgram(SceGxmShaderPatcher *sp, SceGxmShaderPatcherId id,
	SceGxmOutputRegisterFormat f, SceGxmMultisampleMode m, const SceGxmBlendInfo *b,
	const SceGxmProgram *v, SceGxmFragmentProgram **out)
{
	(void)sp; (void)id; (void)f; (void)b; (void)v;
	*out = malloc(16);
	memcpy(*out, &m, sizeof(m));
	return 0;
}
SceGxmMultisampleMode standin_fragment_mode(const SceGxmFragmentProgram *p)
{
	SceGxmMultisampleMode m;
	memcpy(&m, p, sizeof(m));
	return m;
}
int sceGxmShaderPatcherReleaseVertexProgram(SceGxmShaderPatcher *sp, SceGxmVertexProgram *p) { (void)sp; free(p); return 0; }
int sceGxmShaderPatcherReleaseFragmentProgram(SceGxmShaderPatcher *sp, SceGxmFragmentProgram *p) { (void)sp; free(p); return 0; }

unsigned int sceGxmProgramGetDefaultUniformBufferSize(const SceGxmProgram *p) { return p->defaultWords; }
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

/* Element by element; with padOddArrays, arrays of odd-sized vectors get a
 * stride rounded up to even, so the fast path must not be chosen. */
int sceGxmSetUniformDataF(void *buf, const SceGxmProgramParameter *p, unsigned int off,
                          unsigned int count, const float *v)
{
	g.setUniformDataF++;
	unsigned int stride = p->comps;
	if (g.padOddArrays && p->array > 1 && (stride & 1))
		stride++;
	if (off + count > p->comps * p->array)
		return SCE_GXM_ERROR_INVALID_VALUE;
	for (unsigned int i = 0; i < count; i++) {
		unsigned int c = off + i;
		((float *)buf)[p->resource + (c / p->comps) * stride + c % p->comps] = v[i];
	}
	return 0;
}

void sceGxmSetVertexProgram(SceGxmContext *c, const SceGxmVertexProgram *p) { (void)c; g.setVertexProgram++; g.vertex = p; }
void sceGxmSetFragmentProgram(SceGxmContext *c, const SceGxmFragmentProgram *p) { (void)c; g.setFragmentProgram++; g.fragment = p; }
int sceGxmSetVertexStream(SceGxmContext *c, unsigned int i, const void *d) { (void)c; g.setVertexStream++; g.stream[i] = d; return 0; }
int sceGxmSetFragmentTexture(SceGxmContext *c, unsigned int i, const SceGxmTexture *t) { (void)c; g.setFragmentTexture++; g.tex[i] = *t; return 0; }
static float g_ub[2][64];
int sceGxmReserveVertexDefaultUniformBuffer(SceGxmContext *c, void **b) { (void)c; g.reserveVertex++; *b = g_ub[0]; return 0; }
int sceGxmReserveFragmentDefaultUniformBuffer(SceGxmContext *c, void **b) { (void)c; g.reserveFragment++; *b = g_ub[1]; return 0; }
void (*standin_draw_hook)(SceGxmPrimitiveType, SceGxmIndexFormat, const void *, unsigned int);

int sceGxmDraw(SceGxmContext *c, SceGxmPrimitiveType pr, SceGxmIndexFormat f, const void *i, unsigned int n)
{
	(void)c; (void)pr; (void)f; (void)i; (void)n;
	g.draw++;
	memcpy(g.vertexUniforms, g_ub[0], sizeof(g.vertexUniforms));
	if (standin_draw_hook)
		standin_draw_hook(pr, f, i, n);
	if (g.drawLogCount < STANDIN_DRAW_LOG) {
		unsigned int k = g.drawLogCount;
		g.drawLog[k].stream0 = g.stream[0];
		g.drawLog[k].indices = i;
		g.drawLog[k].indexCount = n;
		g.drawLog[k].tex0 = g.tex[0];
		g.drawLog[k].vertex = g.vertex;
		g.drawLog[k].fragment = g.fragment;
		memcpy(g.drawLog[k].uniforms, g_ub[0], sizeof(g.drawLog[k].uniforms));
	}
	g.drawLogCount++;
	return 0;
}
void sceGxmSetFrontPolygonMode(SceGxmContext *c, SceGxmPolygonMode m) { (void)c; g.polygon[0] = m; g.setPolygon++; }
void sceGxmSetBackPolygonMode(SceGxmContext *c, SceGxmPolygonMode m) { (void)c; g.polygon[1] = m; }
void sceGxmSetCullMode(SceGxmContext *c, SceGxmCullMode m) { (void)c; (void)m; }
void sceGxmSetFrontDepthFunc(SceGxmContext *c, SceGxmDepthFunc f) { (void)c; g.depthFunc[0] = f; }
void sceGxmSetBackDepthFunc(SceGxmContext *c, SceGxmDepthFunc f) { (void)c; g.depthFunc[1] = f; }
void sceGxmSetFrontDepthWriteEnable(SceGxmContext *c, SceGxmDepthWriteMode m) { (void)c; g.depthWrite[0] = m; }
void sceGxmSetBackDepthWriteEnable(SceGxmContext *c, SceGxmDepthWriteMode m) { (void)c; g.depthWrite[1] = m; }
void sceGxmSetTwoSidedEnable(SceGxmContext *c, SceGxmTwoSidedMode m) { (void)c; g.twoSided = m; }
static void set_stencil(int face, SceGxmStencilFunc func, SceGxmStencilOp sf, SceGxmStencilOp df,
                        SceGxmStencilOp dp, unsigned char cm, unsigned char wm)
{
	g.setStencil++;
	g.stencil[face].func = func;
	g.stencil[face].fail = sf;
	g.stencil[face].depthFail = df;
	g.stencil[face].depthPass = dp;
	g.stencil[face].compareMask = cm;
	g.stencil[face].writeMask = wm;
}
void sceGxmSetFrontStencilFunc(SceGxmContext *c, SceGxmStencilFunc func, SceGxmStencilOp sf, SceGxmStencilOp df, SceGxmStencilOp dp, unsigned char cm, unsigned char wm)
{ (void)c; set_stencil(0, func, sf, df, dp, cm, wm); }
void sceGxmSetBackStencilFunc(SceGxmContext *c, SceGxmStencilFunc func, SceGxmStencilOp sf, SceGxmStencilOp df, SceGxmStencilOp dp, unsigned char cm, unsigned char wm)
{ (void)c; set_stencil(1, func, sf, df, dp, cm, wm); }
void sceGxmSetFrontStencilRef(SceGxmContext *c, unsigned int ref) { (void)c; g.stencil[0].ref = ref; }
void sceGxmSetBackStencilRef(SceGxmContext *c, unsigned int ref) { (void)c; g.stencil[1].ref = ref; }
void sceGxmSetRegionClip(SceGxmContext *c, SceGxmRegionClipMode m, unsigned int a, unsigned int b, unsigned int x, unsigned int y) { (void)c; (void)m; (void)a; (void)b; (void)x; (void)y; }
void sceGxmSetViewport(SceGxmContext *c, float a, float b, float x, float y, float z, float w) { (void)c; (void)a; (void)b; (void)x; (void)y; (void)z; (void)w; }
void sceGxmSetViewportEnable(SceGxmContext *c, SceGxmViewportMode m) { (void)c; (void)m; }


/* Textures: the data pointer is kept in control words 2 and 3 (word 0
 * holds the filter vgx writes itself), so tests can
 * tell which texture a draw used. */
static int tex_init(SceGxmTexture *t, const void *data)
{
	memset(t, 0, sizeof(*t));
	memcpy((uint8_t *)t + 8, &data, sizeof(data)); /* words 2 and 3 */
	return 0;
}
const void *standin_texture_data(const SceGxmTexture *t)
{
	const void *p;
	memcpy(&p, (const uint8_t *)t + 8, sizeof(p));
	return p;
}
int sceGxmTextureInitLinear(SceGxmTexture *t, const void *d, SceGxmTextureFormat f, unsigned int w, unsigned int h, unsigned int m)
{ (void)f; (void)w; (void)h; g.texMips = m; g.texInit = 'L'; return tex_init(t, d); }
int sceGxmTextureInitSwizzled(SceGxmTexture *t, const void *d, SceGxmTextureFormat f, unsigned int w, unsigned int h, unsigned int m)
{ (void)f; (void)w; (void)h; g.texMips = m; g.texInit = 'S'; return tex_init(t, d); }
int sceGxmTextureInitSwizzledArbitrary(SceGxmTexture *t, const void *d, SceGxmTextureFormat f, unsigned int w, unsigned int h, unsigned int m)
{ (void)f; (void)w; (void)h; g.texMips = m; g.texInit = 'A'; return tex_init(t, d); }
int sceGxmTextureSetPalette(SceGxmTexture *t, const void *p) { (void)t; g.palette = p; return 0; }
int sceGxmTextureSetMinFilter(SceGxmTexture *t, SceGxmTextureFilter f) { (void)t; (void)f; return 0; }
int sceGxmTextureSetMagFilter(SceGxmTexture *t, SceGxmTextureFilter f) { (void)t; (void)f; return 0; }
int sceGxmTextureSetMipFilter(SceGxmTexture *t, SceGxmTextureMipFilter f) { t->generic.mip_filter = f != 0; return 0; }
int sceGxmTextureSetLodBias(SceGxmTexture *t, unsigned int b) { t->generic.lod_bias = b & 63; return b > 63 ? SCE_GXM_ERROR_INVALID_VALUE : 0; }
int sceGxmTextureSetUAddrMode(SceGxmTexture *t, SceGxmTextureAddrMode m) { (void)t; (void)m; return 0; }
int sceGxmTextureSetVAddrMode(SceGxmTexture *t, SceGxmTextureAddrMode m) { (void)t; (void)m; return 0; }

void standins_reset_counts(void)
{
	g.setVertexProgram = g.setFragmentProgram = g.setVertexStream = g.setFragmentTexture = 0;
	g.reserveVertex = g.reserveFragment = g.draw = g.setUniformDataF = 0;
	g.drawLogCount = 0;
	g.setStencil = 0;
}
