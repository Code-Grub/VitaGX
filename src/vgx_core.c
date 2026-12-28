/*
 * vgx core: GXM init, display queue, screen target, clearing, frames.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * The overall GXM bring-up order follows Sony's sample flow, which vita2d
 * (MIT, Sergi Granell) also uses. See CREDITS.md.
 */
#include <stdlib.h>
#include <string.h>
#include <psp2/display.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include "vgx_internal.h"
#include "vgx_profile_internal.h"

static void free_target(vgxRenderTarget *t);

#define VGX_FRAME_SLOTS 2

typedef struct {
	void *address;
} vgxDisplayData;

typedef struct {
	float x, y;
} vgxClearVertex;

/* SCE_GXM_MULTISAMPLE_NONE, _2X and _4X are 0, 1 and 2. */
#define MULTISAMPLE_MODES 3

static struct {
	int initialized;
	volatile int vsync;

	SceGxmContextParams contextParams;
	SceGxmContext *context;
	void *vdmRingBuffer;
	void *vertexRingBuffer;
	void *fragmentRingBuffer;
	void *fragmentUsseRingBuffer;

	SceGxmShaderPatcher *patcher;
	void *patcherBuffer;
	void *patcherVertexUsse;
	void *patcherFragmentUsse;

	vgxRenderTarget screen;
	vgxRenderTarget *offscreen;  /* targets from vgxRenderTargetCreateFromTexture */
	unsigned int backIndex;
	unsigned int frontIndex;

	vgxRenderTarget *drawTarget; /* target of the open scene, or NULL */
	int inFrame;
	int screenDrawn;             /* this frame has drawn on the screen */
	uint32_t frameCount;

	/* Built-in clear pass. */
	SceGxmShaderPatcherId clearVertexId;
	SceGxmShaderPatcherId clearFragmentId;
	SceGxmVertexProgram *clearVertexProgram;
	SceGxmFragmentProgram *clearFragmentProgram[MULTISAMPLE_MODES]; /* by target mode */
	const SceGxmProgramParameter *clearColorParam;
	vgxClearVertex *clearVertices;
	uint16_t *clearIndices;

	/* Per-frame memory. Slot i is reused every second frame, after the GPU
	 * has written slotSerial[i] to the notification word. */
	volatile unsigned int *notification;
	uint32_t sceneSerial;
	uint32_t slotSerial[VGX_FRAME_SLOTS];
	uint8_t *frameMem[VGX_FRAME_SLOTS];
	size_t frameMemSize;
	size_t frameMemUsed;
	unsigned int frameSlot;
	uint32_t frameIndex;
} s;

/* ------------------------------------------------------------------ */

static void display_callback(const void *callbackData)
{
	const vgxDisplayData *data = (const vgxDisplayData *)callbackData;
	SceDisplayFrameBuf fb;

	memset(&fb, 0, sizeof(fb));
	fb.size        = sizeof(fb);
	fb.base        = data->address;
	fb.pitch       = VGX_SCREEN_STRIDE;
	fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
	fb.width       = VGX_SCREEN_WIDTH;
	fb.height      = VGX_SCREEN_HEIGHT;
	sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);

	if (s.vsync)
		sceDisplayWaitVblankStart();
}

static void *patcher_host_alloc(void *userData, unsigned int size)
{
	(void)userData;
	return malloc(size);
}

static void patcher_host_free(void *userData, void *mem)
{
	(void)userData;
	free(mem);
}

/* ------------------------------------------------------------------ */

void vgxInitParamsDefault(vgxInitParams *p)
{
	memset(p, 0, sizeof(*p));
	p->parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
	p->vsync = 1;
	p->patcherBufferSize = 64 * 1024;
	p->patcherVertexUsseSize = 64 * 1024;
	p->patcherFragmentUsseSize = 64 * 1024;
	p->frameMemSize = 1024 * 1024;
}

static int init_context(const vgxInitParams *p)
{
	unsigned int vdmSize = p->vdmRingSize ? p->vdmRingSize : SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
	unsigned int vertexSize = p->vertexRingSize ? p->vertexRingSize : SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE;
	unsigned int fragmentSize = p->fragmentRingSize ? p->fragmentRingSize : SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
	unsigned int usseSize = p->fragmentUsseRingSize ? p->fragmentUsseRingSize : SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;

	s.vdmRingBuffer = vgxi_AllocMapped(p->ringMemory,
		vdmSize, SCE_GXM_MEMORY_ATTRIB_READ);
	s.vertexRingBuffer = vgxi_AllocMapped(p->ringMemory,
		vertexSize, SCE_GXM_MEMORY_ATTRIB_READ);
	s.fragmentRingBuffer = vgxi_AllocMapped(p->ringMemory,
		fragmentSize, SCE_GXM_MEMORY_ATTRIB_READ);

	unsigned int fragmentUsseOffset = 0;
	s.fragmentUsseRingBuffer = vgxi_FragmentUsseAlloc(
		usseSize, &fragmentUsseOffset);

	if (!s.vdmRingBuffer || !s.vertexRingBuffer || !s.fragmentRingBuffer ||
	    !s.fragmentUsseRingBuffer)
		return SCE_GXM_ERROR_OUT_OF_MEMORY;

	SceGxmContextParams *cp = &s.contextParams;
	memset(cp, 0, sizeof(*cp));
	cp->hostMem = malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
	cp->hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
	cp->vdmRingBufferMem = s.vdmRingBuffer;
	cp->vdmRingBufferMemSize = vdmSize;
	cp->vertexRingBufferMem = s.vertexRingBuffer;
	cp->vertexRingBufferMemSize = vertexSize;
	cp->fragmentRingBufferMem = s.fragmentRingBuffer;
	cp->fragmentRingBufferMemSize = fragmentSize;
	cp->fragmentUsseRingBufferMem = s.fragmentUsseRingBuffer;
	cp->fragmentUsseRingBufferMemSize = usseSize;
	cp->fragmentUsseRingBufferOffset = fragmentUsseOffset;

	if (!cp->hostMem)
		return SCE_GXM_ERROR_OUT_OF_MEMORY;

	return sceGxmCreateContext(cp, &s.context);
}

/* Depth and stencil for t: tiled S8D24 in RAM, one value per sample: a
 * pixel is 1 wide and 2 high with 2X MSAA, 2 by 2 with 4X. */
static int init_depth(vgxRenderTarget *t)
{
	unsigned int alignedW = VGX_ALIGN(t->width, SCE_GXM_TILE_SIZEX);
	unsigned int alignedH = VGX_ALIGN(t->height, SCE_GXM_TILE_SIZEY);
	if (t->multisample != SCE_GXM_MULTISAMPLE_NONE)
		alignedH *= 2;
	if (t->multisample == SCE_GXM_MULTISAMPLE_4X)
		alignedW *= 2;
	unsigned int samples = alignedW * alignedH;

	t->depthData = vgxAlloc(VGX_MEM_RAM, 4 * samples);
	t->stencilData = vgxAlloc(VGX_MEM_RAM, 4 * samples);
	if (!t->depthData || !t->stencilData)
		return SCE_GXM_ERROR_OUT_OF_MEMORY;

	int err = sceGxmDepthStencilSurfaceInit(&t->depthSurface,
		SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24,
		SCE_GXM_DEPTH_STENCIL_SURFACE_TILED,
		alignedW, t->depthData, t->stencilData);
	if (err < 0)
		return err;

	/* With force-load off (the default), GXM fills depth with this value at
	 * the start of every scene. That is our depth clear. */
	sceGxmDepthStencilSurfaceSetBackgroundDepth(&t->depthSurface, t->clearDepth);
	/* Stencil starts at 0 the same way (hardware run 35: nothing left over
	 * in 120 frames). */
	sceGxmDepthStencilSurfaceSetBackgroundStencil(&t->depthSurface, 0);
	t->hasDepth = 1;
	return 0;
}

/* With MSAA the GPU averages each pixel's samples as it writes a tile out,
 * so color surfaces stay the size of the target. */
static SceGxmColorSurfaceScaleMode color_scale(const vgxRenderTarget *t)
{
	return t->multisample == SCE_GXM_MULTISAMPLE_NONE ? SCE_GXM_COLOR_SURFACE_SCALE_NONE
	                                                  : SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE;
}

static int create_gxm_target(vgxRenderTarget *t)
{
	SceGxmRenderTargetParams rtp;
	memset(&rtp, 0, sizeof(rtp));
	rtp.flags = 0;
	rtp.width = t->width;
	rtp.height = t->height;
	/* What GXM plans for; a frame can have more. */
	rtp.scenesPerFrame = 1;
	rtp.multisampleMode = (uint16_t)t->multisample;
	rtp.multisampleLocations = 0; /* the hardware's own */
	rtp.driverMemBlock = -1;
	return sceGxmCreateRenderTarget(&rtp, &t->gxmTarget);
}

static int init_screen(SceGxmMultisampleMode multisample)
{
	vgxRenderTarget *t = &s.screen;
	int err;

	memset(t, 0, sizeof(*t));
	t->width = VGX_SCREEN_WIDTH;
	t->height = VGX_SCREEN_HEIGHT;
	t->multisample = multisample;
	t->bufferCount = VGX_DISPLAY_BUFFER_COUNT;
	t->isDisplay = 1;
	t->clearFlags = VGX_CLEAR_ALL;
	t->clearColor = 0x000000FF;
	t->clearDepth = 1.0f;

	err = create_gxm_target(t);
	if (err < 0)
		return err;

	for (unsigned int i = 0; i < t->bufferCount; i++) {
		/* A block of its own: the display needs it aligned to one. */
		t->colorData[i] = vgxi_AllocMapped(VGX_MEM_VRAM,
			4 * VGX_SCREEN_STRIDE * VGX_SCREEN_HEIGHT,
			SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
		if (!t->colorData[i])
			return SCE_GXM_ERROR_OUT_OF_MEMORY;

		/* Start black so nothing stale flashes on the first flip. */
		uint32_t *px = (uint32_t *)t->colorData[i];
		for (unsigned int n = 0; n < VGX_SCREEN_STRIDE * VGX_SCREEN_HEIGHT; n++)
			px[n] = 0xFF000000;

		err = sceGxmColorSurfaceInit(&t->colorSurface[i],
			SCE_GXM_COLOR_FORMAT_A8B8G8R8,
			SCE_GXM_COLOR_SURFACE_LINEAR,
			color_scale(t),
			SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,
			t->width, t->height, VGX_SCREEN_STRIDE,
			t->colorData[i]);
		if (err < 0)
			return err;

		err = sceGxmSyncObjectCreate(&t->syncObject[i]);
		if (err < 0)
			return err;
	}

	err = init_depth(t);
	if (err < 0)
		return err;

	s.backIndex = 0;
	s.frontIndex = t->bufferCount - 1;
	return 0;
}

static int init_patcher(const vgxInitParams *p)
{
	unsigned int vOffset = 0, fOffset = 0;

	s.patcherBuffer = vgxAlloc(VGX_MEM_RAM, p->patcherBufferSize);
	s.patcherVertexUsse = vgxi_VertexUsseAlloc(p->patcherVertexUsseSize, &vOffset);
	s.patcherFragmentUsse = vgxi_FragmentUsseAlloc(p->patcherFragmentUsseSize, &fOffset);
	if (!s.patcherBuffer || !s.patcherVertexUsse || !s.patcherFragmentUsse)
		return SCE_GXM_ERROR_OUT_OF_MEMORY;

	SceGxmShaderPatcherParams pp;
	memset(&pp, 0, sizeof(pp));
	pp.hostAllocCallback = patcher_host_alloc;
	pp.hostFreeCallback = patcher_host_free;
	pp.bufferMem = s.patcherBuffer;
	pp.bufferMemSize = p->patcherBufferSize;
	pp.vertexUsseMem = s.patcherVertexUsse;
	pp.vertexUsseMemSize = p->patcherVertexUsseSize;
	pp.vertexUsseOffset = vOffset;
	pp.fragmentUsseMem = s.patcherFragmentUsse;
	pp.fragmentUsseMemSize = p->patcherFragmentUsseSize;
	pp.fragmentUsseOffset = fOffset;

	return sceGxmShaderPatcherCreate(&pp, &s.patcher);
}

static int init_clear(void)
{
	const SceGxmProgram *vgxp = (const SceGxmProgram *)vgx_clear_v_gxp;
	const SceGxmProgram *fgxp = (const SceGxmProgram *)vgx_clear_f_gxp;
	int err;

	err = vgxShaderRegister(vgxp, &s.clearVertexId);
	if (err < 0)
		return err;
	err = vgxShaderRegister(fgxp, &s.clearFragmentId);
	if (err < 0)
		return err;

	const SceGxmProgramParameter *posParam =
		sceGxmProgramFindParameterByName(vgxp, "aPosition");
	s.clearColorParam = sceGxmProgramFindParameterByName(fgxp, "uClearColor");
	if (!posParam || !s.clearColorParam)
		return SCE_GXM_ERROR_INVALID_VALUE;

	SceGxmVertexAttribute attr;
	memset(&attr, 0, sizeof(attr));
	attr.streamIndex = 0;
	attr.offset = 0;
	attr.format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
	attr.componentCount = 2;
	attr.regIndex = sceGxmProgramParameterGetResourceIndex(posParam);

	SceGxmVertexStream stream;
	memset(&stream, 0, sizeof(stream));
	stream.stride = sizeof(vgxClearVertex);
	stream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;

	err = sceGxmShaderPatcherCreateVertexProgram(s.patcher, s.clearVertexId,
		&attr, 1, &stream, 1, &s.clearVertexProgram);
	if (err < 0)
		return err;

	for (int m = 0; m < MULTISAMPLE_MODES; m++) {
		err = sceGxmShaderPatcherCreateFragmentProgram(s.patcher, s.clearFragmentId,
			SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, (SceGxmMultisampleMode)m,
			NULL, vgxp, &s.clearFragmentProgram[m]);
		if (err < 0)
			return err;
	}

	/* One full-screen quad. Vertex and index data share one RAM block. */
	uint8_t *mem = vgxAlloc(VGX_MEM_RAM, 4 * sizeof(vgxClearVertex) + 6 * sizeof(uint16_t));
	if (!mem)
		return SCE_GXM_ERROR_OUT_OF_MEMORY;

	s.clearVertices = (vgxClearVertex *)mem;
	s.clearIndices = (uint16_t *)(mem + 4 * sizeof(vgxClearVertex));

	s.clearVertices[0] = (vgxClearVertex){ -1.0f, -1.0f };
	s.clearVertices[1] = (vgxClearVertex){  1.0f, -1.0f };
	s.clearVertices[2] = (vgxClearVertex){ -1.0f,  1.0f };
	s.clearVertices[3] = (vgxClearVertex){  1.0f,  1.0f };

	const uint16_t idx[6] = { 0, 1, 2, 2, 1, 3 };
	memcpy(s.clearIndices, idx, sizeof(idx));
	return 0;
}

static int init_frame_mem(size_t size, vgxMemType type)
{
	s.frameMemSize = VGX_ALIGN(size, 4096);
	for (unsigned int i = 0; i < VGX_FRAME_SLOTS; i++) {
		s.frameMem[i] = vgxi_AllocMapped(type, s.frameMemSize,
			SCE_GXM_MEMORY_ATTRIB_READ);
		if (!s.frameMem[i])
			return SCE_GXM_ERROR_OUT_OF_MEMORY;
	}

	/* Word 0 of the process's notification region counts finished scenes. */
	s.notification = sceGxmGetNotificationRegion();
	if (!s.notification)
		return SCE_GXM_ERROR_INVALID_POINTER;
	s.notification[0] = 0;
	return 0;
}

int vgxInit(const vgxInitParams *params)
{
	vgxInitParams p;
	int err;

	if (s.initialized)
		return 0;

	if (params)
		p = *params;
	else
		vgxInitParamsDefault(&p);

	if (!p.parameterBufferSize)
		p.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
	if (!p.patcherBufferSize)
		p.patcherBufferSize = 64 * 1024;
	if (!p.patcherVertexUsseSize)
		p.patcherVertexUsseSize = 64 * 1024;
	if (!p.patcherFragmentUsseSize)
		p.patcherFragmentUsseSize = 64 * 1024;
	if (!p.frameMemSize)
		p.frameMemSize = 1024 * 1024;

	if ((unsigned int)p.multisample > SCE_GXM_MULTISAMPLE_4X)
		return SCE_GXM_ERROR_INVALID_VALUE;

	s.vsync = p.vsync;

	SceGxmInitializeParams ip;
	memset(&ip, 0, sizeof(ip));
	ip.flags = 0;
	ip.displayQueueMaxPendingCount = VGX_DISPLAY_BUFFER_COUNT - 1;
	ip.displayQueueCallback = display_callback;
	ip.displayQueueCallbackDataSize = sizeof(vgxDisplayData);
	ip.parameterBufferSize = p.parameterBufferSize;

	err = sceGxmInitialize(&ip);
	if (err < 0)
		return err;

	s.initialized = 1;

	if ((err = init_context(&p)) < 0 ||
	    (err = init_screen(p.multisample)) < 0 ||
	    (err = init_patcher(&p)) < 0 ||
	    (err = init_clear()) < 0 ||
	    (err = init_frame_mem(p.frameMemSize, p.frameMemory)) < 0 ||
	    (err = vgxi_DrawInit()) < 0) {
		vgxFini();
		return err;
	}

	return 0;
}

void vgxFinish(void)
{
	if (s.context) {
		/* A held draw belongs before the wait. */
		vgxi_FlushHeldDraw();
		sceGxmFinish(s.context);
	}
}

void vgxFini(void)
{
	if (!s.initialized)
		return;

#ifdef VGX_PROFILE
	vgxi_ProfFini();
#endif
	vgxFinish();
	sceGxmDisplayQueueFinish();

	while (s.offscreen) {
		vgxRenderTarget *t = s.offscreen;
		s.offscreen = t->next;
		free_target(t);
	}

	vgxi_DrawFini();
	for (unsigned int i = 0; i < VGX_FRAME_SLOTS; i++)
		vgxFree(s.frameMem[i]);

	if (s.patcher) {
		if (s.clearVertexProgram)
			sceGxmShaderPatcherReleaseVertexProgram(s.patcher, s.clearVertexProgram);
		for (int m = 0; m < MULTISAMPLE_MODES; m++)
			if (s.clearFragmentProgram[m])
				sceGxmShaderPatcherReleaseFragmentProgram(s.patcher, s.clearFragmentProgram[m]);
		if (s.clearVertexId)
			vgxShaderUnregister(s.clearVertexId);
		if (s.clearFragmentId)
			vgxShaderUnregister(s.clearFragmentId);
		sceGxmShaderPatcherDestroy(s.patcher);
	}
	vgxFree(s.clearVertices);
	vgxFree(s.patcherBuffer);
	vgxi_VertexUsseFree(s.patcherVertexUsse);
	vgxi_FragmentUsseFree(s.patcherFragmentUsse);

	vgxRenderTarget *t = &s.screen;
	for (unsigned int i = 0; i < VGX_DISPLAY_BUFFER_COUNT; i++) {
		if (t->syncObject[i])
			sceGxmSyncObjectDestroy(t->syncObject[i]);
		vgxFree(t->colorData[i]);
	}
	vgxFree(t->depthData);
	vgxFree(t->stencilData);
	if (t->gxmTarget)
		sceGxmDestroyRenderTarget(t->gxmTarget);

	if (s.context)
		sceGxmDestroyContext(s.context);
	free(s.contextParams.hostMem);
	vgxFree(s.vdmRingBuffer);
	vgxFree(s.vertexRingBuffer);
	vgxFree(s.fragmentRingBuffer);
	vgxi_FragmentUsseFree(s.fragmentUsseRingBuffer);

	vgxi_MemFini();
	sceGxmTerminate();
	memset(&s, 0, sizeof(s));
}

void vgxSetVsync(int enable)
{
	s.vsync = enable;
}

SceGxmContext *vgxi_Context(void)
{
	return s.context;
}

SceGxmContext *vgxGetContext(void)
{
	/* Waiting 2D sprites go first, then the caller may set programs,
	 * streams or textures with raw GXM calls, so the next vgx draw writes
	 * all of them again. */
	vgxi_StateRaw();
	return s.context;
}

SceGxmShaderPatcher *vgxGetShaderPatcher(void)
{
	return s.patcher;
}

/* ------------------------------------------------------------------ */

int vgxShaderRegister(const SceGxmProgram *program, SceGxmShaderPatcherId *outId)
{
	int err = sceGxmProgramCheck(program);
	if (err < 0)
		return err;
	return sceGxmShaderPatcherRegisterProgram(s.patcher, program, outId);
}

void vgxShaderUnregister(SceGxmShaderPatcherId id)
{
	if (s.patcher && id)
		sceGxmShaderPatcherUnregisterProgram(s.patcher, id);
}

/* ------------------------------------------------------------------ */

vgxRenderTarget *vgxGetScreen(void)
{
	return s.initialized ? &s.screen : NULL;
}

/* Color surface format for a texture format, or 0 when vgx cannot render
 * into it. The texture and color format enums use different bit layouts,
 * so each pair is listed. */
static int color_format_for(SceGxmTextureFormat tf, SceGxmColorFormat *out)
{
	switch (tf) {
	case SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR:
		*out = SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR;
		return 1;
	case SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB:
		*out = SCE_GXM_COLOR_FORMAT_U5U6U5_RGB;
		return 1;
	case SCE_GXM_TEXTURE_FORMAT_U5U6U5_BGR:
		*out = SCE_GXM_COLOR_FORMAT_U5U6U5_BGR;
		return 1;
	case SCE_GXM_TEXTURE_FORMAT_U4U4U4U4_ABGR:
		*out = SCE_GXM_COLOR_FORMAT_U4U4U4U4_ABGR;
		return 1;
	case SCE_GXM_TEXTURE_FORMAT_U1U5U5U5_ABGR:
		*out = SCE_GXM_COLOR_FORMAT_U1U5U5U5_ABGR;
		return 1;
	default:
		return 0;
	}
}

/* Free what an offscreen target holds. The GPU must be done with it. */
static void free_target(vgxRenderTarget *t)
{
	vgxFree(t->depthData);
	vgxFree(t->stencilData);
	if (t->gxmTarget)
		sceGxmDestroyRenderTarget(t->gxmTarget);
	free(t);
}

int vgxRenderTargetCreateFromTexture(vgxRenderTarget **out, vgxTexture *tex,
                                     unsigned int flags)
{
	SceGxmColorFormat cf;
	int err;

	if (out)
		*out = NULL;
	if (!s.initialized || !out || !tex || !tex->data ||
	    tex->layout != VGX_TEX_LINEAR || !tex->bytesPerTexel ||
	    !color_format_for(tex->format, &cf) ||
	    ((flags & VGX_TARGET_MSAA_2X) && (flags & VGX_TARGET_MSAA_4X)))
		return -1;

	vgxRenderTarget *t = calloc(1, sizeof(*t));
	if (!t)
		return SCE_GXM_ERROR_OUT_OF_MEMORY;

	t->width = tex->width;
	t->height = tex->height;
	t->multisample = flags & VGX_TARGET_MSAA_4X ? SCE_GXM_MULTISAMPLE_4X
	               : flags & VGX_TARGET_MSAA_2X ? SCE_GXM_MULTISAMPLE_2X
	               : SCE_GXM_MULTISAMPLE_NONE;
	t->bufferCount = 1;
	t->texture = tex;
	t->clearFlags = VGX_CLEAR_ALL;
	t->clearColor = 0x00000000;
	t->clearDepth = 1.0f;

	err = create_gxm_target(t);
	if (err < 0)
		goto fail;

	/* The texture's rows are its stride apart (a multiple of 8 texels for
	 * vgx linear textures); the color surface writes them the same way. */
	err = sceGxmColorSurfaceInit(&t->colorSurface[0], cf,
		SCE_GXM_COLOR_SURFACE_LINEAR,
		color_scale(t),
		SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,
		t->width, t->height, tex->stride / tex->bytesPerTexel,
		tex->data);
	if (err < 0)
		goto fail;
	t->colorData[0] = tex->data;

	if (flags & VGX_TARGET_DEPTH) {
		err = init_depth(t);
		if (err < 0)
			goto fail;
	} else {
		err = sceGxmDepthStencilSurfaceInitDisabled(&t->depthSurface);
		if (err < 0)
			goto fail;
	}

	t->next = s.offscreen;
	s.offscreen = t;
	*out = t;
	return 0;

fail:
	free_target(t);
	return err;
}

void vgxRenderTargetDelete(vgxRenderTarget *t)
{
	if (!t || t == &s.screen || t == s.drawTarget)
		return;

	vgxRenderTarget **link = &s.offscreen;
	while (*link && *link != t)
		link = &(*link)->next;
	if (!*link)
		return; /* not ours */
	*link = t->next;

	vgxFinish();
	free_target(t);
}

unsigned int vgxRenderTargetGetWidth(const vgxRenderTarget *t)
{
	return t ? t->width : 0;
}

unsigned int vgxRenderTargetGetHeight(const vgxRenderTarget *t)
{
	return t ? t->height : 0;
}

vgxTexture *vgxRenderTargetGetTexture(const vgxRenderTarget *t)
{
	return t ? t->texture : NULL;
}

void vgxRenderTargetSetClear(vgxRenderTarget *t, unsigned int flags,
                             uint32_t color, float depth)
{
	if (!t)
		return;
	t->clearFlags = flags;
	t->clearColor = color;
	t->clearDepth = depth;
	if (t->hasDepth)
		sceGxmDepthStencilSurfaceSetBackgroundDepth(&t->depthSurface, depth);
}

static void set_default_state(vgxRenderTarget *t)
{
	SceGxmContext *ctx = s.context;

	/* GL-style mapping: NDC x and y in [-1, 1] with +y up, z in [-1, 1]
	 * mapped to depth [0, 1]. */
	float hw = 0.5f * (float)t->width;
	float hh = 0.5f * (float)t->height;
	sceGxmSetViewportEnable(ctx, SCE_GXM_VIEWPORT_ENABLED);
	sceGxmSetViewport(ctx, hw, hw, hh, -hh, 0.5f, 0.5f);

	sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
	/* The last scene may have ended with lines or points. */
	sceGxmSetFrontPolygonMode(ctx, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
	sceGxmSetBackPolygonMode(ctx, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
	sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_NONE, 0, 0, 0, 0);
	sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
	sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_ENABLED);

	/* The context keeps the last scene's stencil state, which could reject
	 * the clear quad or let it write the stencil buffer. */
	sceGxmSetTwoSidedEnable(ctx, SCE_GXM_TWO_SIDED_DISABLED);
	sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP,
		SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xFF, 0xFF);
}

static void clear_color(vgxRenderTarget *t)
{
	SceGxmContext *ctx = s.context;
	uint32_t c = t->clearColor;
	float rgba[4] = {
		(float)((c >> 24) & 0xFF) / 255.0f,
		(float)((c >> 16) & 0xFF) / 255.0f,
		(float)((c >>  8) & 0xFF) / 255.0f,
		(float)( c        & 0xFF) / 255.0f,
	};

	sceGxmSetVertexProgram(ctx, s.clearVertexProgram);
	sceGxmSetFragmentProgram(ctx, s.clearFragmentProgram[t->multisample]);

	/* The clear quad must not touch depth. */
	sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
	sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);

	void *uniforms = NULL;
	sceGxmReserveFragmentDefaultUniformBuffer(ctx, &uniforms);
	sceGxmSetUniformDataF(uniforms, s.clearColorParam, 0, 4, rgba);

	sceGxmSetVertexStream(ctx, 0, s.clearVertices);
	sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
	           s.clearIndices, 6);
}

/* ------------------------------------------------------------------ */

/* Wait until the GPU has finished the scene numbered serial. */
static void wait_scene(uint32_t serial)
{
	if (!serial || !s.notification)
		return;
	/* About 2 s at most, so a GPU fault cannot hang the app here. */
	for (int i = 0; i < 20000; i++) {
		if ((int32_t)(s.notification[0] - serial) >= 0)
			return;
		sceKernelDelayThread(100);
	}
}

int vgxFrameBegin(void)
{
	if (!s.initialized || s.inFrame)
		return -1;
	s.frameSlot = s.frameIndex++ % VGX_FRAME_SLOTS;
#ifdef VGX_PROFILE
	uint64_t before = vgxi_ProfNow();
	wait_scene(s.slotSerial[s.frameSlot]);
	vgxi_ProfFrameBegin(before, vgxi_ProfNow());
#else
	wait_scene(s.slotSerial[s.frameSlot]);
#endif
	s.slotSerial[s.frameSlot] = 0;
	s.frameMemUsed = 0;
	s.inFrame = 1;
	return 0;
}

void *vgxFrameAlloc(size_t size, size_t align)
{
	if (!s.inFrame || size == 0)
		return NULL;
	/* A waiting 2D batch holds the free memory; send it first. */
	vgxi_FlushPending();
	if (align == 0)
		align = 16;
	if (align & (align - 1))
		return NULL;
	size_t start = VGX_ALIGN(s.frameMemUsed, align);
	if (start + size > s.frameMemSize || start + size < start)
		return NULL;
	s.frameMemUsed = start + size;
	return s.frameMem[s.frameSlot] + start;
}

void *vgxi_FrameReserve(size_t align, size_t *avail)
{
	*avail = 0;
	if (!s.inFrame)
		return NULL;
	size_t start = VGX_ALIGN(s.frameMemUsed, align);
	if (start >= s.frameMemSize)
		return NULL;
	*avail = s.frameMemSize - start;
	return s.frameMem[s.frameSlot] + start;
}

void vgxi_FrameCommit(const void *end)
{
	const uint8_t *base = s.frameMem[s.frameSlot];
	const uint8_t *e = (const uint8_t *)end;
	if (s.inFrame && e >= base + s.frameMemUsed && e <= base + s.frameMemSize)
		s.frameMemUsed = (size_t)(e - base);
}

/* End the open scene. */
static void end_scene(void)
{
	vgxRenderTarget *t = s.drawTarget;
	if (!t)
		return;

	/* 2D sprites still waiting belong to this scene. */
	vgxi_FlushPending();
	vgxi_StateEndScene();

	/* The GPU writes the serial once the scene's fragments are done. The
	 * frame's last serial frees its vgxFrameAlloc memory (scenes finish in
	 * the order they were submitted). */
	SceGxmNotification done;
	done.address = s.notification;
	done.value = ++s.sceneSerial;
	if (done.value == 0)
		done.value = ++s.sceneSerial;
	s.slotSerial[s.frameSlot] = done.value;
	sceGxmEndScene(s.context, NULL, &done);

	s.drawTarget = NULL;
}

/* Queue the screen's back buffer for display. The display waits for the
 * scenes drawn on it, through its sync object, and not for others. */
static void show_screen(void)
{
	vgxRenderTarget *t = &s.screen;
	unsigned int back = s.backIndex;
	sceGxmPadHeartbeat(&t->colorSurface[back], t->syncObject[back]);

	vgxDisplayData data;
	data.address = t->colorData[back];
#ifdef VGX_PROFILE
	uint64_t before = vgxi_ProfNow();
#endif
	sceGxmDisplayQueueAddEntry(t->syncObject[s.frontIndex],
	                           t->syncObject[back], &data);
#ifdef VGX_PROFILE
	vgxi_ProfQueueWait(before, vgxi_ProfNow());
#endif

	s.frontIndex = back;
	s.backIndex = (back + 1) % t->bufferCount;
	s.frameCount++;
	s.screenDrawn = 0;
}

int vgxFrameDrawOn(vgxRenderTarget *t)
{
	int err;

	if (!s.inFrame || !t)
		return -1;
	if (t == s.drawTarget)
		return 0;
	end_scene();

	unsigned int i = t->isDisplay ? s.backIndex : 0;

	err = sceGxmBeginScene(s.context, 0, t->gxmTarget, NULL, NULL,
		t->isDisplay ? t->syncObject[i] : NULL,
		&t->colorSurface[i], &t->depthSurface);
	if (err < 0)
		return err;

	s.drawTarget = t;
	if (t->isDisplay)
		s.screenDrawn = 1;
	set_default_state(t);

	if (t->clearFlags & VGX_CLEAR_COLOR)
		clear_color(t);

	/* Put back the state set with vgxSet* (defaults if none). */
	vgxi_StateBeginScene(t);
	return 0;
}

void vgxFrameEnd(void)
{
	if (!s.inFrame)
		return;
#ifdef VGX_PROFILE
	vgxi_ProfFrameEnd(s.drawTarget && s.drawTarget->isDisplay, (unsigned int)s.frameMemUsed);
#endif
	end_scene();
	/* Only now: the frame may have come back to the screen. */
	if (s.screenDrawn)
		show_screen();
	s.inFrame = 0;
}

/* Last frame handed to the display queue, for vgx_test screenshots. */
int vgxi_GetLastFrame(const void **data, unsigned int *width,
                      unsigned int *height, unsigned int *stride)
{
	if (!s.initialized || s.frameCount == 0)
		return -1;
	*data = s.screen.colorData[s.frontIndex];
	*width = s.screen.width;
	*height = s.screen.height;
	*stride = VGX_SCREEN_STRIDE;
	return 0;
}

uint32_t vgxGetFrameCount(void)
{
	return s.frameCount;
}
