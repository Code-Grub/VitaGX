/*
 * vgx: a thin graphics layer over the PS Vita's native GXM API.
 *
 * Copyright (c) 2026 the vgx contributors
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. See LICENSE for the full zlib license text.
 *
 * Stage 1 covers the core: GPU memory, GXM context, shader patcher,
 * the display queue, the screen render target with a depth buffer,
 * clearing, and frame begin and end.
 *
 * Stage 2 adds the drawing API, in the spirit of Citro3D: buffers and
 * per-frame memory, vertex layouts, shader programs with uniforms looked up
 * by name, textures, render state (blend, depth, cull, viewport, scissor)
 * and draw calls. State set with vgxSet* stays set until changed, across
 * frames, like Citro3D, except the viewport and scissor, which
 * vgxFrameDrawOn resets to the whole target.
 *
 * Stage 3 adds offscreen render targets: draw into a texture, then sample
 * it in a later scene of the same frame (render to texture).
 *
 * Batched 2D drawing (sprites, sheets, shapes, text) is in vgx2d.h.
 */
#ifndef VGX_H
#define VGX_H

#include <stddef.h>
#include <stdint.h>
#include <psp2/gxm.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VGX_VERSION_MAJOR 0
#define VGX_VERSION_MINOR 5
#define VGX_VERSION_PATCH 0

/* Screen geometry. */
#define VGX_SCREEN_WIDTH   960
#define VGX_SCREEN_HEIGHT  544
#define VGX_SCREEN_STRIDE  1024 /* pixels per row of a display buffer */

/* Number of display buffers that rotate through the display queue. */
#define VGX_DISPLAY_BUFFER_COUNT 2

/* ------------------------------------------------------------------ */
/* GPU memory                                                          */
/* ------------------------------------------------------------------ */

typedef enum {
	/* Main RAM, uncached on the CPU side. Good for vertex and index data,
	 * uniform data and anything the CPU writes often. */
	VGX_MEM_RAM = 0,
	/* CDRAM (video RAM). Fastest for the GPU. Good for render surfaces
	 * and textures. */
	VGX_MEM_VRAM = 1,
} vgxMemType;

/* Allocate GPU-mapped memory (readable and writable by the GPU), aligned to
 * 64 bytes and filled with zeros. Returns NULL on failure. Small
 * allocations share kernel memory blocks, so many of them are fine. Like
 * the rest of vgx, call it from one thread. */
void *vgxAlloc(vgxMemType type, size_t size);

/* Free memory returned by vgxAlloc. NULL is ignored. The GPU must be done
 * with it, so call vgxFinish() first if it may still be in use. */
void vgxFree(void *ptr);

/* Size in bytes of a vgxAlloc allocation, after rounding. */
size_t vgxGetAllocSize(const void *ptr);

/* Memory behind vgxAlloc, with that of textures, buffers and targets. The
 * screen's buffers and the memory for frames are not counted. */
typedef struct {
	size_t used;                  /* bytes in allocations, after rounding */
	size_t reserved;              /* bytes in the kernel blocks they are in */
	unsigned int allocations;
	unsigned int blocks;
} vgxMemStats;

void vgxGetMemStats(vgxMemType type, vgxMemStats *stats);

/* ------------------------------------------------------------------ */
/* Init and shutdown                                                   */
/* ------------------------------------------------------------------ */

typedef struct {
	/* Size of the GXM parameter buffer. 0 uses the GXM default (16 MiB). */
	unsigned int parameterBufferSize;
	/* Wait for vblank on every display flip. Default 1. */
	int vsync;
	/* Sizes for the shader patcher's own memory. 0 uses 64 KiB each. */
	unsigned int patcherBufferSize;
	unsigned int patcherVertexUsseSize;
	unsigned int patcherFragmentUsseSize;
	/* Bytes of per-frame memory (vgxFrameAlloc) for each of the two frames
	 * in flight. 0 uses 1 MiB. */
	unsigned int frameMemSize;
	/* Sizes of the GXM context's ring buffers. 0 uses the GXM defaults
	 * (VDM 128 KiB, vertex 2 MiB, fragment 512 KiB, fragment USSE 16 KiB).
	 * Scenes with thousands of draws may need more. */
	unsigned int vdmRingSize;
	unsigned int vertexRingSize;
	unsigned int fragmentRingSize;
	unsigned int fragmentUsseRingSize;
	/* Where the VDM, vertex and fragment ring buffers live. The GPU reads
	 * them for every draw (the vertex and fragment rings hold each draw's
	 * uniforms). Default VGX_MEM_RAM. vitaGL uses VRAM; on hardware the
	 * two timed the same in every bench scene. */
	vgxMemType ringMemory;
	/* Where per-frame memory (vgxFrameAlloc, vgx2d's vertices) lives.
	 * Default VGX_MEM_RAM; VRAM timed the same on hardware. */
	vgxMemType frameMemory;
	/* Smooth the edges of what is drawn on the screen (MSAA):
	 * SCE_GXM_MULTISAMPLE_2X or _4X. Default SCE_GXM_MULTISAMPLE_NONE.
	 * The screen's depth and stencil buffers take 2 or 4 times the memory
	 * (4 MiB of RAM without it), and drawing takes the GPU longer. */
	SceGxmMultisampleMode multisample;
} vgxInitParams;

/* Fill params with the defaults. */
void vgxInitParamsDefault(vgxInitParams *params);

/* Bring up GXM, the context, the shader patcher and the screen target.
 * Pass NULL for defaults. Returns 0 on success or a negative SCE error. */
int vgxInit(const vgxInitParams *params);

/* Wait for the GPU and the display queue, then free everything vgxInit made. */
void vgxFini(void);

/* Wait until the GPU has finished all submitted work. */
void vgxFinish(void);

void vgxSetVsync(int enable);

/* Raw handles, for anything stage 1 does not wrap yet.
 *
 * vgx draws skip writing the program, vertex streams and textures when
 * they are the same as the last vgx draw wrote. Calling vgxGetContext
 * makes the next vgx draw write all of them again, so raw GXM calls made
 * with a context fetched just before stay safe. Code that keeps the
 * context pointer and changes programs, streams or textures with raw
 * calls between vgx draws calls vgxInvalidateState() after them. */
SceGxmContext *vgxGetContext(void);
void vgxInvalidateState(void);
SceGxmShaderPatcher *vgxGetShaderPatcher(void);

/* ------------------------------------------------------------------ */
/* Shaders (minimal in stage 1)                                        */
/* ------------------------------------------------------------------ */

/* Check a compiled .gxp program and register it with the shader patcher.
 * Returns 0 on success. The program memory must stay valid while registered. */
int vgxShaderRegister(const SceGxmProgram *program, SceGxmShaderPatcherId *outId);
void vgxShaderUnregister(SceGxmShaderPatcherId id);

/* ------------------------------------------------------------------ */
/* Render targets                                                      */
/* ------------------------------------------------------------------ */

typedef struct vgxRenderTarget vgxRenderTarget;

enum {
	VGX_CLEAR_COLOR = 1 << 0,
	VGX_CLEAR_DEPTH = 1 << 1,
	VGX_CLEAR_ALL   = VGX_CLEAR_COLOR | VGX_CLEAR_DEPTH,
};

/* vgx 0.2.0 and before returned this from vgxFrameDrawOn for a target the
 * frame had drawn on already. That is allowed now. */
#define VGX_ERROR_TARGET_USED (-2)

/* The screen. Owned by vgx; valid between vgxInit and vgxFini.
 * Offscreen targets (render to texture) are made from a texture; see
 * vgxRenderTargetCreateFromTexture further down. */
vgxRenderTarget *vgxGetScreen(void);

/* Set how the target is cleared each time vgxFrameDrawOn starts drawing on
 * it, from the next time on. Change it in the middle of a frame to clear
 * the first time and go on with the picture the second.
 * color is 0xRRGGBBAA. depth is 0.0 (near) to 1.0 (far).
 * Without VGX_CLEAR_COLOR the target starts from what it held before
 * (for an offscreen target, the texture's texels).
 * The depth buffer is cleared every scene regardless of flags, because GXM
 * clears it for free from the background depth value and never stores it.
 * The stencil buffer is cleared to 0 the same way. */
void vgxRenderTargetSetClear(vgxRenderTarget *target, unsigned int flags,
                             uint32_t color, float depth);

/* ------------------------------------------------------------------ */
/* Frames                                                              */
/* ------------------------------------------------------------------ */

/* Start a frame. Returns 0 on success. */
int vgxFrameBegin(void);

/* Begin drawing on a target. Ends the scene open on another target, if
 * any, then starts a GXM scene on this one, resets the viewport and
 * scissor to the whole target, and clears as set by
 * vgxRenderTargetSetClear. Other state (program, blend, depth, stencil,
 * cull, textures) carries over.
 * A frame can draw on several targets, and come back to one it has drawn
 * on: draw a texture target, then the screen sampling that texture. A
 * scene samples what the frame's earlier scenes drew. Coming back is a new
 * scene, so it clears again; to keep the picture, first take
 * VGX_CLEAR_COLOR out with vgxRenderTargetSetClear. Depth and stencil
 * always start over. The GPU has work to do for every scene, so use as few
 * as you can. Returns 0 (also when target is already the open one) or a
 * negative error. */
int vgxFrameDrawOn(vgxRenderTarget *target);

/* End the open scene. If the frame drew on the screen, its picture is
 * queued for display. */
void vgxFrameEnd(void);

/* Frames handed to the display queue since vgxInit, those of the optional
 * splash (vgx_splash.h) included. */
uint32_t vgxGetFrameCount(void);

/* Per-frame GPU memory for data used only by this frame's draws, such as
 * vertices built on the CPU each frame. Call between vgxFrameBegin and
 * vgxFrameEnd. The memory stays valid until the GPU has finished this
 * frame; vgxFrameBegin waits for that before handing the same memory out
 * again two frames later. align must be a power of two (0 means 16).
 * Returns NULL when the frame's pool is full (see frameMemSize). */
void *vgxFrameAlloc(size_t size, size_t align);

/* ------------------------------------------------------------------ */
/* Buffers (stage 2)                                                   */
/* ------------------------------------------------------------------ */

/* A block of GPU memory for vertices or indices. data is CPU-writable;
 * change it only while the GPU is not reading it (vgxFinish, or use
 * vgxFrameAlloc for data that changes every frame). */
typedef struct {
	void *data;
	size_t size;
} vgxBuffer;

/* Allocate size bytes. If initial is not NULL, copy size bytes from it.
 * Returns 0 on success, negative on failure. */
int vgxBufferInit(vgxBuffer *buf, vgxMemType type, size_t size, const void *initial);
void vgxBufferFree(vgxBuffer *buf);

/* ------------------------------------------------------------------ */
/* Vertex layouts (stage 2)                                            */
/* ------------------------------------------------------------------ */

#define VGX_MAX_ATTRIBS 8
#define VGX_MAX_STREAMS 4

typedef struct {
	const char *name;               /* attribute name in the vertex shader */
	SceGxmAttributeFormat format;   /* e.g. SCE_GXM_ATTRIBUTE_FORMAT_F32 */
	uint8_t components;             /* 1 to 4 */
	uint8_t stream;                 /* 0 to VGX_MAX_STREAMS - 1 */
	uint16_t offset;                /* byte offset inside one vertex */
} vgxAttrib;

/* How vertex data is laid out: which attribute comes from which stream at
 * which offset, and each stream's stride. GXM bakes this into the vertex
 * program, so a layout is given once, to vgxProgramInit. */
typedef struct {
	unsigned int attribCount;
	vgxAttrib attribs[VGX_MAX_ATTRIBS];
	unsigned int streamCount;       /* highest stream used + 1 */
	uint16_t strides[VGX_MAX_STREAMS];
	int index32;                    /* 1 to index streams with 32-bit indices */
} vgxVertexLayout;

void vgxVertexLayoutInit(vgxVertexLayout *layout);

/* Add an attribute. The name string must stay valid until vgxProgramInit
 * returns. Returns 0, or -1 when the layout is full or an argument is bad. */
int vgxVertexLayoutAdd(vgxVertexLayout *layout, unsigned int stream,
                       const char *name, SceGxmAttributeFormat format,
                       unsigned int components, unsigned int offset);

void vgxVertexLayoutSetStride(vgxVertexLayout *layout, unsigned int stream,
                              unsigned int stride);

/* ------------------------------------------------------------------ */
/* Shader programs and uniforms (stage 2)                              */
/* ------------------------------------------------------------------ */

#define VGX_PROGRAM_VARIANTS 18

typedef enum {
	VGX_STAGE_VERTEX = 0,
	VGX_STAGE_FRAGMENT = 1,
} vgxStage;

/* A vertex and fragment shader pair, patched for one vertex layout. GXM
 * bakes blending and the target's MSAA mode into the fragment program, so
 * the program keeps one fragment variant per blend setting and mode it has
 * been drawn with (up to VGX_PROGRAM_VARIANTS: 6 settings in all 3 modes).
 * Uniforms are kept in CPU copies and uploaded
 * when a draw needs them (see vgxSetUniformSkip), so a value set once
 * stays until changed.
 * Treat the fields as private. */
typedef struct {
	const SceGxmProgram *vertexGxp;
	const SceGxmProgram *fragmentGxp;
	SceGxmShaderPatcherId vertexId;
	SceGxmShaderPatcherId fragmentId;
	SceGxmVertexProgram *vertex;
	SceGxmOutputRegisterFormat outputFormat;
	unsigned int streamCount;

	unsigned int variantCount;
	struct {
		SceGxmBlendInfo blend;
		int blended;
		SceGxmMultisampleMode multisample;
		SceGxmFragmentProgram *program;
	} variants[VGX_PROGRAM_VARIANTS];

	void *uniforms[2];              /* CPU copies, by vgxStage */
	unsigned int uniformBytes[2];   /* bytes uploaded per draw */
	unsigned int samplerMask;       /* fragment texture units it samples */
	uint16_t strides[VGX_MAX_STREAMS]; /* from the layout */
	unsigned int uniformDirty;      /* bit per stage: changed since upload */
} vgxProgram;

/* Register both .gxp programs and create the vertex program for layout,
 * finding each attribute by name. The .gxp memory must stay valid until
 * vgxProgramFini. Returns 0 or a negative error (SCE error, or -1 when an
 * attribute name is not an attribute of the vertex shader). */
int vgxProgramInit(vgxProgram *prog, const SceGxmProgram *vertex,
                   const SceGxmProgram *fragment, const vgxVertexLayout *layout);

/* Release everything vgxProgramInit and the draws made. Waits for the GPU. */
void vgxProgramFini(vgxProgram *prog);

/* Filled by vgxProgramGetUniform. word and words let vgxProgramSetUniformF
 * copy floats straight into the CPU copy; words 0 means it goes through
 * sceGxmSetUniformDataF instead. */
typedef struct {
	const SceGxmProgramParameter *param;
	vgxStage stage;
	uint16_t word;     /* first 32-bit word of the uniform in the buffer */
	uint16_t words;    /* floats it holds, laid out without gaps */
} vgxUniform;

/* Find a uniform in the default uniform buffer by name. Returns 0 and fills
 * out, or -1 if the stage's shader has no such uniform. */
int vgxProgramGetUniform(const vgxProgram *prog, vgxStage stage,
                         const char *name, vgxUniform *out);

/* Set count floats of a uniform, starting at component offset. Matrices
 * are 16 floats; with shaders written as mul(v, M), upload GL-style
 * column-major matrices as they are. Takes effect from the next draw. */
void vgxProgramSetUniformF(vgxProgram *prog, vgxUniform uniform,
                           unsigned int offset, unsigned int count,
                           const float *values);

/* Same, looking the name up each call. Returns -1 if it is not found. */
int vgxProgramSetUniformByName(vgxProgram *prog, vgxStage stage,
                               const char *name, unsigned int count,
                               const float *values);

/* Texture unit of a fragment sampler, for vgxBindTexture. -1 if missing. */
int vgxProgramGetSampler(const vgxProgram *prog, const char *name);

/* ------------------------------------------------------------------ */
/* Textures (stage 2)                                                  */
/* ------------------------------------------------------------------ */

typedef enum {
	/* Rows one after another. Rows are padded to a multiple of 8 texels. */
	VGX_TEX_LINEAR = 0,
	/* Morton (Z) order, which the GPU reads faster. Width and height must
	 * be powers of two, except for DXT textures, which can be any size and
	 * must be swizzled. vgxTextureUpload does the reordering (y in the
	 * lowest bit, as measured on hardware). */
	VGX_TEX_SWIZZLED = 1,
} vgxTexLayout;

/* Treat the fields as read-only. */
typedef struct {
	SceGxmTexture gxm;
	void *data;
	unsigned int width, height;
	unsigned int bytesPerTexel;
	unsigned int stride;            /* bytes per row (linear), 0 if swizzled */
	SceGxmTextureFormat format;
	vgxTexLayout layout;
	/* Compressed formats store blocks of blockW x blockH texels in
	 * blockBytes bytes, and have bytesPerTexel and stride 0. Uncompressed
	 * ones: 1, 1 and bytesPerTexel. */
	unsigned int blockW, blockH, blockBytes;
	unsigned int mipCount;          /* levels, 1 without mipmaps */
	/* P4 and P8 formats: the texture's own palette and its colors, 16 or
	 * 256. NULL and 0 for the others. P4 has bytesPerTexel 0, and blockW 2
	 * and blockBytes 1 for its two texels per byte. */
	uint32_t *palette;
	unsigned int paletteSize;
} vgxTexture;

/* Allocate and set up a texture with one mip level, point filtered,
 * clamped. Supported formats: uncompressed ones of 1, 2, 4 or 8 bytes per
 * texel, such as SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR (bytes R G B A),
 * U5U6U5_RGB, U4U4U4U4_ABGR, U1U5U5U5_ABGR, U8_R111, U8U8_GRGR; P4_ABGR
 * and P8_ABGR, with 16 or 256 colors (see vgxTextureUploadPalette); and, with
 * VGX_TEX_SWIZZLED, the compressed UBC1_ABGR (DXT1), UBC2_ABGR (DXT3) and
 * UBC3_ABGR (DXT5). Compressed textures can't be render targets, and at
 * sizes that aren't powers of two take the memory of the next ones.
 * Returns 0 or a negative error. */
int vgxTextureInit(vgxTexture *tex, unsigned int width, unsigned int height,
                   SceGxmTextureFormat format, vgxTexLayout layout,
                   vgxMemType mem);

/* The same with mipmaps: mipCount levels, each half the size of the one
 * before (rounded down, at least 1), or 0 for all of them down to 1x1.
 * Fill every level, with vgxTextureUploadLevel or vgxTextureGenerateMips.
 * The GPU blends between the two nearest levels; vgxTextureSetLod changes
 * that. Sizes that aren't powers of two take the memory of the next ones.
 * Returns 0 or a negative error, -1 for more levels than the size has. */
int vgxTextureInitMips(vgxTexture *tex, unsigned int width, unsigned int height,
                       SceGxmTextureFormat format, vgxTexLayout layout,
                       vgxMemType mem, unsigned int mipCount);

/* Free the texture memory. The GPU must be done with it (vgxFinish). */
void vgxTextureFree(vgxTexture *tex);

/* Copy texels in the texture's format, rows from top to bottom. pitch is
 * the source's bytes per row; 0 means width * bytesPerTexel. Reorders for
 * swizzled textures. The GPU must not be reading the texture.
 * For DXT formats: the blocks as a DDS file has them, rows of blocks from
 * top to bottom, with pitch the bytes per row of blocks (0 means packed).
 * For P4: two texels per byte, the left one in the low 4 bits, and rows
 * that start on a whole byte. BMP and PNG files have the two the other way
 * round. */
int vgxTextureUpload(vgxTexture *tex, const void *texels, unsigned int pitch);

/* The same for one mip level; level 0 is what vgxTextureUpload fills. A
 * level is width >> level by height >> level texels, at least 1, and pitch
 * 0 means that level's own packed rows. Returns -1 for a level the texture
 * doesn't have. */
int vgxTextureUploadLevel(vgxTexture *tex, unsigned int level,
                          const void *texels, unsigned int pitch);

/* Palette textures (P4 with 16 colors, P8 with 256): each texel is the
 * number of a color. Every one has a palette of its own, all zeros at
 * first. Copy count colors into it, starting at color first. For P4_ABGR
 * and P8_ABGR a color is bytes R G B A, so 0xAABBGGRR. The GPU must not be
 * using the texture, or it may show some new colors early; for colors that
 * change every frame see vgxTextureUsePalette. Returns 0, or -1 for a
 * texture without a palette or colors past its end. */
int vgxTextureUploadPalette(vgxTexture *tex, unsigned int first,
                            const uint32_t *colors, unsigned int count);

/* Draw the texture with another palette from now on: 16 or 256 colors in
 * GPU memory at an address that is a multiple of 64, such as another
 * texture's palette, vgxAlloc's or vgxFrameAlloc(size, 64)'s. It is not
 * copied, so it must stay there while the texture uses it. Draws made
 * before keep their colors, so one frame can draw a sprite in many. NULL
 * goes back to the texture's own. Returns 0 or a negative error. */
int vgxTextureUsePalette(vgxTexture *tex, const void *palette);

/* Fill levels 1 and up from level 0, each texel the average of the 2x2
 * above it. For U8U8U8U8, U8U8, U8, U5U6U5, U4U4U4U4 and U1U5U5U5
 * textures; DXT and palette ones need their levels made beforehand and
 * uploaded.
 * Runs on the CPU, so do it when loading (faster in VGX_MEM_RAM). The GPU
 * must not be using the texture. Returns 0, or -1 if the format can't. */
int vgxTextureGenerateMips(vgxTexture *tex);

/* Returns 0 or a GXM error. mag must be POINT or LINEAR. The mag filter
 * is written into the texture's control word directly, because the SDK's
 * sceGxmTextureSetMagFilter left it unchanged on hardware (run 3). */
int vgxTextureSetFilter(vgxTexture *tex, SceGxmTextureFilter mag,
                        SceGxmTextureFilter min);
/* How mip levels are chosen. ENABLED (what vgxTextureInitMips sets) blends
 * the two nearest levels: trilinear, with a linear min filter. DISABLED
 * takes the nearest one. bias is added to the level: positive is blurrier,
 * from -3.875 to 4 in steps of 1/8 (clamped). The GPU picks levels as if
 * each side were the nearest power of two, so a 100x52 texture is about a
 * third of a level too blurry; a bias of log2(100/128) corrects that.
 * Returns 0 or a GXM error. */
int vgxTextureSetLod(vgxTexture *tex, SceGxmTextureMipFilter filter, float bias);
void vgxTextureSetWrap(vgxTexture *tex, SceGxmTextureAddrMode u,
                       SceGxmTextureAddrMode v);

/* ------------------------------------------------------------------ */
/* Render to texture (stage 3)                                         */
/* ------------------------------------------------------------------ */

/* Flags for vgxRenderTargetCreateFromTexture. */
enum {
	/* Give the target a depth and stencil buffer (S8D24). Without it,
	 * draws on the target ignore the depth test and depth writes. */
	VGX_TARGET_DEPTH = 1 << 0,
	/* Smooth the edges of what is drawn on the target (MSAA) with 2 or 4
	 * samples per pixel; give at most one. The texture keeps its size and
	 * holds the finished average. Depth and stencil take 2 or 4 times the
	 * memory. Independent of the screen's setting. */
	VGX_TARGET_MSAA_2X = 1 << 1,
	VGX_TARGET_MSAA_4X = 1 << 2,
};

/* An offscreen render target that draws into tex (render to texture).
 * tex must be a VGX_TEX_LINEAR texture in one of these formats:
 * U8U8U8U8_ABGR (bytes R G B A), U5U6U5_RGB, U5U6U5_BGR, U4U4U4U4_ABGR or
 * U1U5U5U5_ABGR. Put it in VGX_MEM_VRAM for speed. Row 0 of the texture is
 * the top of the target, as on the screen, so a quad with v = 0 at its top
 * shows the result upright (unlike OpenGL framebuffers).
 * The texture must outlive the target. While the target's scene is open,
 * the texture cannot be bound for sampling (draws return -1).
 * New targets clear color to 0x00000000 and depth to 1.0 each time a frame
 * draws on them; change that with vgxRenderTargetSetClear.
 * Returns 0 and the target in *out, or a negative error: -1 for bad
 * arguments or an unsupported texture, else the SCE error. */
int vgxRenderTargetCreateFromTexture(vgxRenderTarget **out, vgxTexture *tex,
                                     unsigned int flags);

/* Free a target made by vgxRenderTargetCreateFromTexture (not the screen,
 * and not while its scene is open). Waits for the GPU. Leaves the texture. */
void vgxRenderTargetDelete(vgxRenderTarget *target);

/* Size in pixels. */
unsigned int vgxRenderTargetGetWidth(const vgxRenderTarget *target);
unsigned int vgxRenderTargetGetHeight(const vgxRenderTarget *target);

/* The texture an offscreen target draws into, or NULL for the screen. */
vgxTexture *vgxRenderTargetGetTexture(const vgxRenderTarget *target);

/* ------------------------------------------------------------------ */
/* Render state and draws (stage 2)                                    */
/* ------------------------------------------------------------------ */

#define VGX_MAX_TEXTURE_UNITS 16 /* all the GPU has for a pixel shader */

typedef enum {
	VGX_BLEND_NONE = 0,
	VGX_BLEND_ALPHA,         /* src * a + dst * (1 - a) */
	VGX_BLEND_PREMULTIPLIED, /* src + dst * (1 - a) */
	VGX_BLEND_ADD,           /* src + dst */
	VGX_BLEND_MULTIPLY,      /* src * dst */
} vgxBlendMode;

typedef enum {
	VGX_CULL_NONE = 0,
	/* Front faces wind counter-clockwise in normalized device coordinates
	 * (+y up), as in OpenGL. */
	VGX_CULL_BACK,
	VGX_CULL_FRONT,
} vgxCullMode;

/* The program used by the next draws. Its layout decides how many vertex
 * streams must be bound. */
void vgxBindProgram(vgxProgram *prog);

/* Vertex data for a stream (GPU memory from vgxAlloc, a vgxBuffer or
 * vgxFrameAlloc). */
void vgxBindVertexBuffer(unsigned int stream, const void *data);

/* Texture for a fragment texture unit (see vgxProgramGetSampler). NULL
 * unbinds. The texture struct must stay valid while bound. A render
 * target's texture can be bound, but draws with a program that samples
 * that unit fail (-1) while the target's own scene is open. So do draws
 * whose program samples a unit with no texture: they would crash the GPU.
 * (Not after vgxGetContext or vgxInvalidateState, as the program may set
 * textures with raw GXM calls.) */
void vgxBindTexture(unsigned int unit, const vgxTexture *tex);

void vgxSetBlendMode(vgxBlendMode mode);
/* Any GXM blend, color mask included. NULL means no blending. */
void vgxSetBlendInfo(const SceGxmBlendInfo *info);

/* Depth test with func, or always pass when enable is 0. Default: on,
 * SCE_GXM_DEPTH_FUNC_LESS_EQUAL, writes on. */
void vgxSetDepthTest(int enable, SceGxmDepthFunc func);
void vgxSetDepthWrite(int enable);

void vgxSetCullMode(vgxCullMode mode);

/* Stencil. Needs a target with a depth and stencil buffer: the screen, or
 * an offscreen target made with VGX_TARGET_DEPTH. On a target without one
 * the calls are remembered but have no effect. The stencil buffer starts
 * every scene at 0. vgx2d's draws go through the stencil test too. */
typedef enum {
	VGX_FACE_BOTH = 0,
	VGX_FACE_FRONT,         /* counter-clockwise, as for vgxCullMode */
	VGX_FACE_BACK,
} vgxFace;

/* Turn the stencil test on or off. Off: every fragment passes and the
 * stencil buffer is left alone. Default: off. */
void vgxSetStencilTest(int enable);

/* Compare function, reference value and masks (0 to 255) for a face. A
 * fragment passes when (ref & compareMask) func (stored & compareMask).
 * writeMask picks the bits the operations below may change.
 * Default: ALWAYS, ref 0, both masks 0xFF. */
void vgxSetStencilFunc(vgxFace face, SceGxmStencilFunc func,
                       unsigned int ref, unsigned int compareMask,
                       unsigned int writeMask);

/* What happens to the stored value when the stencil test fails, when it
 * passes but the depth test fails, and when both pass. Default: all
 * SCE_GXM_STENCIL_OP_KEEP. */
void vgxSetStencilOp(vgxFace face, SceGxmStencilOp stencilFail,
                     SceGxmStencilOp depthFail, SceGxmStencilOp depthPass);

/* Viewport in pixels of the current target, x and y from the top left.
 * Normalized device coordinates (-1 to 1, +y up) map onto it. w or h of 0
 * means the whole target (the default). vgxFrameDrawOn resets it. */
void vgxSetViewport(int x, int y, unsigned int w, unsigned int h);

/* Only draw inside this rectangle, in pixels from the top left. This is
 * GXM's region clip, which works on the GPU's 32 x 32 tile grid: every
 * edge is rounded outward to a multiple of 32 (hardware runs 2 and 3), so
 * the area drawn can be larger than asked. A rectangle on that grid is
 * exact. For a pixel-exact one, draw the rectangle into the stencil buffer
 * and test against it (vgxSetStencilFunc). vgxFrameDrawOn turns it off. */
void vgxSetScissor(int enable, unsigned int x, unsigned int y,
                   unsigned int w, unsigned int h);

/* Draw count vertices first, first + 1, ... (at most 65536 in total).
 * Returns 0 or a negative error. */
int vgxDrawArrays(SceGxmPrimitiveType prim, unsigned int first, unsigned int count);

/* Draw with an index buffer in GPU memory. */
int vgxDrawElements(SceGxmPrimitiveType prim, SceGxmIndexFormat format,
                    const void *indices, unsigned int count);

/* ------------------------------------------------------------------ */
/* Draw batching and uniform skip                                      */
/* ------------------------------------------------------------------ */

/* Default size limits of vgxSetBatchLimits. */
#define VGX_BATCH_DEFAULT_MAX       256
#define VGX_BATCH_DEFAULT_MAX_COPY  32

/* Join small draws into one GPU draw. Off by default.
 *
 * With it on, a triangle draw (list, strip or fan) of up to the size
 * limit is held back. The next draw joins it when nothing it depends on
 * changed in between: the same program and textures, no state call that
 * changes blend, depth, stencil, cull, viewport or scissor, no uniform of the
 * program set to a new value (setting the same value is fine), and its
 * vertex streams are the held draw's or the same buffers further on by a
 * whole number of vertices (so draws from one big vertex buffer, or from
 * vgxFrameAlloc blocks one after another with a stride that is a
 * multiple of 16, join). Anything else sends the held draw first. A held
 * draw that nothing joined goes out exactly as without batching.
 * The picture is the same: triangles keep their order and winding.
 *
 * Joined draws become one 16-bit indexed triangle list in the frame's
 * memory (vgxFrameAlloc), except runs of triangle-list vgxDrawArrays
 * over the next vertices, which need no index writes at all.
 *
 * A held draw's errors from sceGxmDraw are not returned (draws return 0
 * once held). Raw GXM calls need vgxGetContext as before, which sends a
 * held draw first. */
void vgxSetBatching(int enable);

/* maxIndices: draws with more vertices or indices go out alone (0 = the
 * default, 256). maxCopyIndices: vgxDrawElements draws are only held up
 * to this many indices, because joining them reads the indices back from
 * GPU memory, which is slow for the CPU (default 32; 0 holds none). */
void vgxSetBatchLimits(unsigned int maxIndices, unsigned int maxCopyIndices);

/* Skip uploading uniforms again when a draw uses the same program as
 * the draw before it and none of its uniform values changed since (set
 * the same value is not a change). GXM then keeps reading the last
 * upload. On by default since hardware runs 25 and 26 (same pictures;
 * 12 to 21% less CPU per frame when values repeat, within 1% when they
 * change every draw). vgxSetUniformSkip(0) uploads at every draw. */
void vgxSetUniformSkip(int enable);

/* ------------------------------------------------------------------ */
/* Profiler                                                            */
/* ------------------------------------------------------------------ */

/* Only in a vgx built with the CMake option VGX_PROFILE (off by default);
 * otherwise vgxProfileGet returns -1 and the overlay never shows, and the
 * draw path carries no profiling code at all.
 *
 * A frame runs from one vgxFrameBegin to the next. gpuWaitMs is the part
 * vgxFrameBegin and vgxFrameEnd spent waiting for the GPU to finish an
 * older frame (with vsync on, that includes waiting for the display): a high wait means the
 * GPU or vsync sets the pace, a low one means the CPU does. Times are
 * averages over 30 frames; counts are the last finished frame's.
 *
 * The clocks are the ones the system runs at, read every 30 frames. A
 * plugin can change them while the scePowerSet... calls still return 0:
 * tell vgxProfileExpectClocks what the game asked for and clocksLow says
 * when it runs slower than that.
 *
 * gpuSharedMs is GPU time that something outside the game seems to take at
 * every refresh of the screen, 0 when there is no sign of it. It is worked
 * out from 120 frames, and only in a steady scene, with vsync off, whose
 * pace the GPU sets: 0 is no proof that the game has the GPU to itself. */
typedef struct {
	float fps;
	float frameMs;       /* vgxFrameBegin to vgxFrameBegin */
	float gpuWaitMs;     /* waiting for the GPU */
	float cpuMs;         /* frameMs - gpuWaitMs */
	unsigned int drawCalls;      /* vgxDrawArrays / vgxDrawElements calls */
	unsigned int gpuDraws;       /* GPU draws they made (after batching) */
	unsigned int merged;         /* draws joined into another by batching */
	unsigned int uniformUploads; /* uniform buffers uploaded */
	unsigned int uniformSkips;   /* uploads the uniform skip saved */
	unsigned int frameMemBytes;  /* vgxFrameAlloc memory used */
	unsigned int frames;         /* frames counted since vgxInit */
	int cpuMHz, busMHz, gpuMHz, xbarMHz; /* the clocks now */
	int clocksLow;       /* 1: a clock is below what the game asked for */
	float gpuSharedMs;   /* taken by something else each screen refresh */
} vgxProfileStats;

/* Returns 0 and fills out, or -1 when vgx was built without VGX_PROFILE. */
int vgxProfileGet(vgxProfileStats *out);

/* The clocks the game set, in MHz, for clocksLow and a warning in the
 * overlay; 0 leaves one unchecked. Call it after the scePowerSet... calls.
 * It sets no clock itself. */
void vgxProfileExpectClocks(int cpu, int bus, int gpu, int xbar);

/* Show the numbers in a small panel at the top left of the screen. It is
 * drawn with vgx2d at vgxFrameEnd, when the scene open then is the
 * screen's, and leaves the draw state, vgx2d's settings and all counts as
 * they were. Hidden by default. */
void vgxProfileShowOverlay(int show);

#ifdef __cplusplus
}
#endif

#endif /* VGX_H */
