# vgx: detailed notes

The long-form companion to the top-level `README.md`: each part of the
library, the tools and every test pack, with what hardware testing found.

A thin C graphics library for the PS Vita that talks to GXM directly, in the
spirit of Citro3D on the 3DS. The goal is a native API that homebrew ports
can use in place of vitaGL. The name reads as "Vita GX", after GXM.

License: zlib (see `LICENSE`), the library's built-in shaders included.
The default 2D font is Spleen 8x16 (BSD 2-Clause), and some examples and
tests use shaders from vita2d (MIT) and other projects; see `CREDITS.md`.

## 2D API (vgx2d, passed on hardware in run 17)

`include/vgx2d.h` adds what most homebrew needs first: sprites, sprite
sheets, solid rectangles, lines, quads with a color per corner, and
bitmap text, all batched. Each call writes four vertices into per-frame
memory; quads with the same texture and blend mode go to the GPU as one
draw (up to 10,000), and the batch is sent by itself before any other
vgx draw or state call, `vgxFrameAlloc`, `vgxGetContext` or the end of
the scene, so 2D and 3D draws mix in order.

```c
#include <vgx2d.h>

vgxInit(NULL);
vgx2dInit();
...
vgxFrameBegin();
vgxFrameDrawOn(vgxGetScreen());
vgx2dDrawRect(10, 10, 220, 40, VGX2D_RGBA(40, 40, 60, 255));
vgx2dDrawText(NULL, 20, 22, 1.0f, VGX2D_WHITE, "Hello Vita");   /* built-in 8x16 font */
vgx2dDrawCell(&walkSheet, frame, x, y, VGX2D_WHITE);             /* sprite sheet cell */

vgx2dSprite s;                                                   /* every option */
vgx2dSpriteInit(&s, &ship);
vgx2dSpriteCenterOrigin(&s);
s.x = 480; s.y = 272; s.rotation = angle; s.scaleX = s.scaleY = 2;
vgx2dDrawSprite(&s);
vgxFrameEnd();
```

Coordinates are pixels of the target being drawn on (it follows texture
targets by itself), or any 2D space with `vgx2dSetProjection`. Colors are
0xRRGGBBAA and multiply the texture. Blend modes come from
`vgx2dSetBlendMode` (alpha by default); filter and wrap are the texture's
own; `vgxSetScissor` clips 2D too. Text: `vgx2dDrawText`,
`vgx2dDrawTextf`, `vgx2dMeasureText`, and `vgx2dFontInit` for a font of
your own from a grid of glyphs. `vgx2dGetStats` counts quads, draws and
dropped quads. The shaders are vcg builds of the bench's sprite shaders
(`shaders/vgx2d_*.cg`). Test pack: `vgx_sprite2d.vpk` (below).

Hardware run 17 (Dec 22): the 2D test pack passed 20 of 20. In the bench,
sprites drawn through vgx2d one call each cost the same as vertices
written by hand into one batch (about 0.88 µs a sprite, the bench's own
position maths included) and gave byte-for-byte the same pictures. For
2,000 sprites that a homebrew would draw one draw at a time, vgx2d cut
CPU time from 6.85 to 1.79 ms a frame and frame time from 10.74 to
8.24 ms. Rotated sprites cost about 2.2 µs each (the sine and cosine),
text about 0.56 µs a glyph. Summary: `docs/hardware-results.md`.

## Maths (vgx_math.h, NEON; passed on hardware in run 23)

`include/vgx_math.h`: `vgxVec2/3/4`, `vgxQuat` and a column-major
`vgxMat4`, laid out as the rest of vgx expects, so a matrix goes to a
`mul(v, M)` shader as it is. Builders (`vgxMat4Perspective`, `Frustum`,
`Ortho`, `LookAt`, `RotationX/Y/Z/Axis`, `FromQuat`, `FromTRS`), GL-style
in-place changes (`vgxMat4Translate`, `Scale`, `RotateX/Y/Z`, `Rotate`:
m = m * T, like glTranslatef), multiply, batch multiply, transpose,
inverse (general, rigid), normal matrix, determinant, vector transforms
one at a time or in batches, batch normalize, quaternion multiply,
rotate, Euler, slerp and nlerp, and a fast `vgxSinCos`. Small vector
helpers are inline C.

```c
#include <vgx_math.h>

vgxMat4 proj, view, vp, model, mvp;
vgxMat4Perspective(&proj, vgxRadians(60.0f), 960.0f / 544.0f, 0.1f, 100.0f);
vgxMat4LookAt(&view, vgxVec3Make(0, 2, 8), vgxVec3Make(0, 0, 0), vgxVec3Make(0, 1, 0));
vgxMat4Mul(&vp, &proj, &view);

vgxMat4Translation(&model, x, y, z);
vgxMat4RotateY(&model, angle);
vgxMat4Mul(&mvp, &vp, &model);
vgxProgramSetUniformF(&prog, uMvp, 0, 16, mvp.m);

/* or a frame's worth at once: */
vgxMat4MulArray(mvps, &vp, models, count);
```

Every function that works on whole matrices or arrays has a NEON
version (intrinsics in `src/vgx_math_neon.c`; `vgxMat4MulVec4` and
`vgxQuatMul` in `src/vgx_math_neon_asm.S`, because GCC moves a float
struct argument into a NEON register through the stack) and a plain C
version in `src/vgx_math.c`, doing its sums in the same order. The C
version is what other CPUs build; on the Vita each public function uses
whichever hardware run 23 found faster: NEON for everything except
`vgxQuatMul` (C 156 ns, NEON 224) and `vgxMat4MulVec4` (a tie, C). A
matrix multiply is 260 ns with NEON against 1,322 with C, a batch of
vec4 transforms 54 ns a vector against 163. `VGX_MATH_NO_NEON` builds C
only. Full table: `docs/testing.md`.

Checks: `tests/host` runs the test pack's 17 CPU checks on the PC (C)
and, with `arm-linux-gnueabihf-gcc` and `qemu-arm` installed, as ARMv7
NEON code on qemu's Cortex-A9: 17 of 17, and the NEON results equal the
C results bit for bit everywhere but normalize. Test pack:
`examples/mathtest` (see below).

## Status: vcg shader compiler (fragment and vertex) passed on hardware

Stage 1 and stage 2 (below) passed on a Vita on Dec 22, 2026 (stage 2: 15
of 15 in hardware run 4), and render to texture passed 11 of 11 in run 5.
The first milestone of `vcg`, a Cg-subset shader compiler (see Tools),
passed its Vita test pack 16 of 16 in run 6 and, with a scheduling fix
found by that run, 17 of 17 in run 7. The rebuilt `vgx_vcgtest.vpk`
replays run 6 to confirm the fix's cause (see `docs/testing.md`). Run 8
confirmed it. vcg milestone 3 adds vertex shaders; its test pack
(`vgx_vcgvert.vpk`) passed 23 of 23 in hardware run 12. vcg
milestone 4 (comparisons, `if`, loops, `discard`, lighting maths, texture
reads at computed coordinates) is built and checked on the PC; its test
pack (`vgx_vcgflow.vpk`) passed 18 of 18 in hardware run 22.

Render to texture (stage 3, passed on hardware in run 5):

- `vgxRenderTargetCreateFromTexture(&target, &tex, flags)` makes an
  offscreen target that draws into a linear texture (RGBA8, RGB565, BGR565,
  RGBA4444 or RGBA5551). `VGX_TARGET_DEPTH` adds a depth and stencil
  buffer; without it the depth test is off on that target.
  `vgxRenderTargetDelete` frees it.
- A frame can draw on several targets: `vgxFrameDrawOn` ends the open
  scene and starts one on the next target, and a scene samples what the
  frame's earlier scenes drew.
- It can come back to a target it has drawn on, the screen included (run
  50). That is a new scene, which clears the target as
  `vgxRenderTargetSetClear` says; set `VGX_CLEAR_DEPTH` alone before it to
  go on with the picture. Depth and stencil always start over.
- Every scene costs time, however small: 24 on 96x64 textures and one on
  the screen took 17 to 20 ms a frame.
- Viewport and scissor reset to the whole target on every
  `vgxFrameDrawOn`; other state carries over. Row 0 of the texture is the
  top, so it samples upright with v = 0 at the top.
- A draw that would sample the texture its own scene is drawing into is
  refused.

Stage 2:

- Buffers: `vgxBufferInit` / `vgxBufferFree` (GPU memory plus an initial
  copy) and `vgxFrameAlloc`, per-frame memory for data built every frame.
  Two pools rotate; `vgxFrameBegin` waits on a GXM notification until the
  GPU is done with a pool before reusing it.
- Vertex layouts: `vgxVertexLayoutAdd(layout, stream, "aPosition", format,
  components, offset)` and `vgxVertexLayoutSetStride`. Attributes are
  matched to the vertex shader by name.
- Programs: `vgxProgramInit(prog, vertexGxp, fragmentGxp, layout)`.
  Uniforms by name (`vgxProgramGetUniform`, `vgxProgramSetUniformF`,
  `vgxProgramSetUniformByName`) are kept in CPU copies and uploaded on every
  draw, so a value set once stays. `vgxProgramGetSampler` gives a sampler's
  texture unit. GXM bakes blending into fragment programs, so a program
  makes one fragment variant per blend setting, on first use.
- Textures: `vgxTextureInit` (linear, or swizzled for power-of-two sizes),
  `vgxTextureUpload` (does the row padding or the swizzle),
  `vgxTextureSetFilter`, `vgxTextureSetWrap`. Uncompressed formats only.
- State, kept until changed, like Citro3D: `vgxBindProgram`,
  `vgxBindVertexBuffer`, `vgxBindTexture`, `vgxSetBlendMode` (none, alpha,
  premultiplied, add, multiply) or `vgxSetBlendInfo` (any GXM blend),
  `vgxSetDepthTest`, `vgxSetDepthWrite`, `vgxSetCullMode` (GL winding),
  `vgxSetViewport`, `vgxSetScissor`.
- Draws: `vgxDrawArrays` (built-in sequential indices, up to 65536 vertices)
  and `vgxDrawElements`.

Hardware run 2 passed 10 of 15 stage 2 tests; the swizzle order and cull
winding were fixed from it. Run 3 passed 14 of 15 and confirmed
those fixes. Scissor is GXM's region clip, which rounds edges outward to
the GPU's 32 px tile grid, so it is only exact for rectangles on that grid.
Bilinear filtering came out point sampled because the SDK's
`sceGxmTextureSetMagFilter` left the mag field unchanged; vgx now writes it
directly (run 4 checks this).

Stage 1 (core), passed on hardware:

- GPU memory: `vgxAlloc` / `vgxFree` for RAM (uncached) and CDRAM, plus
  vertex and fragment USSE memory for the shader patcher.
- GXM init and shutdown: context, ring buffers, shader patcher.
- Display queue with double buffering and vsync control.
- Screen render target: color surfaces, sync objects, S8D24 depth/stencil.
- Clearing: color through a built-in clear pass, depth through GXM's
  background depth (free at the start of every scene).
- Frames: `vgxFrameBegin`, `vgxFrameDrawOn`, `vgxFrameEnd`, with a GL-style
  viewport (+y up, NDC z -1..1 mapped to depth 0..1).
- `vgxShaderRegister` for precompiled `.gxp` programs.

Shared memory blocks, passed on hardware (run 40):

- The system hands out GPU memory in steps of 4 KiB (RAM) or 256 KiB
  (CDRAM). `vgxAlloc` puts small allocations together in blocks of 512 KiB
  or 2 MiB, and textures, buffers and targets all go through it. Anything
  over a quarter of that gets a block just big enough, whose unused end is
  handed out too once the shared ones are full.
- Allocations are aligned to 64 bytes and filled with zeros. A block goes
  back to the system when the last allocation in it is freed.
- `vgxGetMemStats` tells how much is in use and how much is reserved.
- As before, free memory only when the GPU is done with it (`vgxFinish`).
  A mistake there can now show up as wrong pixels in something else.

Compressed textures, passed on hardware (run 38):

- `vgxTextureInit` takes `SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR` (DXT1),
  `UBC2_ABGR` (DXT3) and `UBC3_ABGR` (DXT5) with `VGX_TEX_SWIZZLED`; GXM
  has no linear DXT textures. `UBC1_1BGR` is DXT1 without its transparent
  texels.
- `vgxTextureUpload` takes the blocks as a DDS file has them and puts them
  in the GPU's order. It writes DXT3 and DXT5 blocks with color0 <= color1
  the other way round, because the GPU would decode them wrongly.
- Any size works, filtering and repeat included. One that isn't a power of
  two takes the memory of the next powers of two (100x52 takes 128x64).
- They can't be render targets.

```c
vgxTexture tex;
vgxTextureInit(&tex, 256, 256, SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR,
               VGX_TEX_SWIZZLED, VGX_MEM_VRAM);
vgxTextureUpload(&tex, ddsPixels, 0);   /* the top mip level's blocks */
```

Palette textures, passed on hardware (run 47):

- `SCE_GXM_TEXTURE_FORMAT_P8_ABGR` has one byte per texel, the number of
  one of 256 colors; `P4_ABGR` has 4 bits, for 16 colors. A 512x512
  texture takes 1024 KiB as RGBA8, 257 KiB as P8 and 128 KiB as P4. The
  Vita drew all three equally fast.
- P4 rows start on a whole byte, and the left texel of a byte is its low 4
  bits. Swizzled P4 needs sides that are powers of two, as other
  uncompressed formats do.
- Each texture has its own palette, `tex.palette`.
  `vgxTextureUploadPalette` copies colors into it. `vgxTextureUsePalette`
  draws the texture with other colors in GPU memory instead, without
  copying them, and draws made earlier in the frame keep theirs.
- Linear filtering mixes the colors, not the numbers: the picture is the
  same as from an RGBA8 texture.
- `vgxTextureGenerateMips` can't average palette textures. Make the levels
  beforehand and use `vgxTextureUploadLevel`.

```c
vgxTexture tex;
vgxTextureInit(&tex, 64, 64, SCE_GXM_TEXTURE_FORMAT_P4_ABGR, VGX_TEX_SWIZZLED, VGX_MEM_VRAM);
vgxTextureUpload(&tex, texels, 0);
vgxTextureUploadPalette(&tex, 0, colors, 16);

/* the same sprite in the second player's colors: */
uint32_t *blue = vgxAlloc(VGX_MEM_RAM, 16 * 4);     /* once */
memcpy(blue, blueColors, 16 * 4);
vgx2dDrawTexture(&tex, x1, y1, VGX2D_WHITE);
vgxTextureUsePalette(&tex, blue);
vgx2dDrawTexture(&tex, x2, y2, VGX2D_WHITE);
vgxTextureUsePalette(&tex, NULL);                   /* its own again */
```

Mipmaps, passed on hardware (run 39):

- `vgxTextureInitMips` is `vgxTextureInit` with a number of levels, or 0
  for all of them down to 1x1. It works for every format and layout
  `vgxTextureInit` takes. A full chain costs a third more memory at powers
  of two; other sizes take the memory of the next powers of two.
- `vgxTextureUploadLevel` fills one level. `vgxTextureGenerateMips` makes
  levels 1 and up from level 0 by averaging 2x2 texels, on the CPU, for
  the 8, 565, 4444 and 1555 formats. DXT levels must be made beforehand;
  a DDS file usually has them, one after another. At an odd size the last
  row or column of a level doesn't count towards the next.
- `vgxTextureSetLod` picks between blending the two nearest levels (the
  default) and taking the nearest, and adds a bias to the level. With a
  linear min filter, blending is trilinear filtering.
- The GPU picks levels as if each side were the nearest power of two. A
  100x52 texture drawn at its own size is already a third of the way to
  level 1; `vgxTextureSetLod(&tex, filter, log2f(100 / 128.0f))` puts that
  right. Powers of two need nothing.
- A linear texture with mipmaps can be a render target, which draws on
  level 0. The other levels don't follow by themselves.

```c
vgxTexture tex;
vgxTextureInitMips(&tex, 256, 256, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR,
                   VGX_TEX_SWIZZLED, VGX_MEM_RAM, 0);
vgxTextureUpload(&tex, pixels, 0);
vgxTextureGenerateMips(&tex);
vgxTextureSetFilter(&tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);

/* or with ready-made DXT5 levels, straight from a DDS file: */
vgxTextureInitMips(&tex, w, h, SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR,
                   VGX_TEX_SWIZZLED, VGX_MEM_VRAM, 0);
for (unsigned int l = 0; l < tex.mipCount; l++) {
	unsigned int lw = w >> l ? w >> l : 1, lh = h >> l ? h >> l : 1;
	vgxTextureUploadLevel(&tex, l, blocks, 0);
	blocks += (lw + 3) / 4 * ((lh + 3) / 4) * tex.blockBytes;
}
```

Stencil, passed on hardware (run 36):

- `vgxSetStencilTest` turns the test on; `vgxSetStencilFunc` sets the
  compare function, reference value and masks, `vgxSetStencilOp` what
  happens to the stored value. Like other state they stay set until
  changed, across frames and targets.
- The stencil buffer starts every scene at 0 and is not kept between
  frames, so draw the mask in the same scene that uses it.
- `VGX_FACE_FRONT` and `VGX_FACE_BACK` set one face. While the faces
  differ vgx turns on GXM's two-sided mode, and gives back faces the same
  depth state as front ones.
- On a target without `VGX_TARGET_DEPTH` the state is kept but does
  nothing.

Drawing through a mask:

```c
vgxSetStencilTest(1);
vgxSetStencilFunc(VGX_FACE_BOTH, SCE_GXM_STENCIL_FUNC_ALWAYS, 1, 0xFF, 0xFF);
vgxSetStencilOp(VGX_FACE_BOTH, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP,
                SCE_GXM_STENCIL_OP_REPLACE);
/* ... draw the mask shape: stores 1 where it passes the depth test ... */
vgxSetStencilFunc(VGX_FACE_BOTH, SCE_GXM_STENCIL_FUNC_EQUAL, 1, 0xFF, 0xFF);
vgxSetStencilOp(VGX_FACE_BOTH, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP,
                SCE_GXM_STENCIL_OP_KEEP);
/* ... draw what should show only inside the mask ... */
vgxSetStencilTest(0);
```

The mask shape is drawn in color too; to store only, give
`vgxSetBlendInfo` a color mask of `SCE_GXM_COLOR_MASK_NONE`.

MSAA, passed on hardware (run 44):

- `multisample` in `vgxInitParams` sets the screen's mode for as long as
  vgx runs. `VGX_TARGET_MSAA_2X` or `VGX_TARGET_MSAA_4X` sets a texture
  target's; the modes don't depend on each other.
- The GPU averages the samples itself as it writes the picture, so color
  buffers and textures keep their size and there is nothing to resolve.
  Depth and stencil are kept per sample: 4 MiB of RAM for a 960x544
  target without MSAA, 8 MiB at 2X, 16 MiB at 4X.
- It smooths the edges of triangles, where they cut through each other,
  and the edges of a stencil mask. It doesn't smooth the inside of a
  texture, or edges a shader makes with `discard`.
- Sprites and text at whole pixels come out the same as without it.
- GXM needs a fragment program made for the target's mode. vgx makes them
  as they are needed. Fragment programs made with the raw shader patcher
  must be given the mode of the target they draw on.
- Time on the Vita for a 960x544 target: 1.9 ms cleared, and 2.1 ms at 2X
  and 2.8 ms at 4X; with four blended layers over all of it 5.1, 5.4 and
  6.3 ms.

```c
vgxInitParams params;
vgxInitParamsDefault(&params);
params.multisample = SCE_GXM_MULTISAMPLE_4X;    /* the screen */
vgxInit(&params);

vgxRenderTargetCreateFromTexture(&rt, &tex, VGX_TARGET_DEPTH | VGX_TARGET_MSAA_4X);
```

Not yet (stage 3 and later):

- PVRTC textures, uniform buffers other
  than the default, swizzled or tiled render targets, float render targets.
- System-app mode.

## Shaders

vgx works with precompiled `.gxp` blobs, so apps need nothing extra on the
Vita. `tools/vcg` (below) is an open offline compiler in progress; until it
has passed on hardware, the early examples use vita2d's compiled shaders (the library's own
shaders are all built by vcg). Runtime compiling
on the Vita is what `libvcg` is for, with no Sony file. Sony files are never
shipped.

## Tools

`tools/gxptool` is an open shader assembler in progress, run on your PC. It
reads and writes `.gxp` files, disassembles them to Sony-style text and
assembles that text back. All seven vita2d shaders rebuild from text byte
for byte. It can also build a new shader from scratch: declare named
inputs, uniforms, samplers and literals at the top of a short-form `.gxs`
file and it lays out every table and header field itself. See its README.

`tools/vcg` is an open compiler for a subset of Cg, run on your PC
(fragment shaders with inputs, uniforms, one texture fetch per
coordinate, mul, add, subtract, min, max, saturate, clamp, lerp, dot,
division, frac, floor, swizzles and constructors, and since milestone 4
comparisons, `if`/`else`, loops unrolled at compile time, `discard`,
`rsqrt`/`exp`/`log`/`pow`/`normalize` and texture reads at computed
coordinates; vertex shaders with attributes, matrices, struct uniforms and
outputs). It compiles to
gxptool's short form and writes the `.gxp` with gxptool's code. Ten
Sony-compiled fragment shaders rewritten as Cg come out equal to the
originals except the GUIDs, and 17 vertex shaders behave the same as
Sony's (5 equal except the GUIDs). See its README.

## Test results

Every test pack writes its results to `ux0:data/vgx/<TITLEID>/` on the
Vita (`results.txt`, a screenshot, and `log.txt` for scripted runs
through `examples/common/vgx_test.h`). How to run each pack and what it should
show: `docs/testing.md`.

## Build

Needs VitaSDK with `VITASDK` set and `$VITASDK/bin` on `PATH`.

```sh
cmake -S . -B build
cmake --build build -j4
```

Outputs `build/libvgx.a`, `build/examples/cube/vgx_cube.vpk`,
`build/examples/shadertest/vgx_shadertest.vpk`,
`build/examples/stage2/vgx_stage2.vpk`, `build/examples/rtt/vgx_rtt.vpk`,
`build/examples/vcgtest/vgx_vcgtest.vpk`,
`build/examples/vcgvert/vgx_vcgvert.vpk`,
`build/examples/sprite2d/vgx_sprite2d.vpk`,
`build/examples/vcgflow/vgx_vcgflow.vpk` and the two bench builds.

Host tests (no Vita needed): `cmake -S tests/host -B build-host
-DVITASDK=$VITASDK && cmake --build build-host && ctest --test-dir
build-host`. They run the draw path, vgx2d and the whole 2D test pack
against stand-in GXM functions and a small software rasterizer, and the
vcg M4 test pack with its real shaders on gxptool's host evaluator.
Turn the demo off with `-DVGX_BUILD_EXAMPLES=OFF`.

## Troubleshooting

### vita-elf-create stops with no message

It exits with code 127, or 0xC0000374 on Windows. This is a VitaSDK bug, not
your code: when a program's code ends less than about 2 KiB before a 64 KiB
boundary, there is no room for the module information vita-elf-create adds,
and it crashes. Any change in code size moves the boundary. Linking with
`-Wl,--gc-sections` is the quickest.

## Splash screen

To show the Vita GX logo when your game starts, call the splash after
`vgxInit`. It takes about 3 seconds, and X, O or START skip it. A game that
doesn't call it has none of it in its file.

```c
#include <vgx_splash.h>

vgxInit(NULL);
vgxSplashRun(NULL);

vgxSplashParams sp;             /* or with your own settings */
vgxSplashParamsDefault(&sp);
sp.style = VGX_SPLASH_SETTLE;
vgxSplashRun(&sp);
```

`vgxSplashParams` sets the length, the style (`VGX_SPLASH_SPIN`, the default,
keeps turning; `VGX_SPLASH_SETTLE` spins in and stops facing you), the skip
buttons, the background color and a per-frame callback. The mesh is made
offline from the logo by `tools/splash/logo2mesh.py`.

### In place of a black screen while loading

`vgxSplashLoad` shows the logo for as long as your game takes to load. Your
load function runs on a thread of its own, so the logo keeps moving, and it
fades out a quarter of a second after the load is done.

```c
static int make_texture(void *arg)      /* runs on the main thread */
{
	Image *im = arg;
	int err = vgxTextureInit(&im->tex, im->w, im->h,
	                         SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_VRAM);
	return err < 0 ? err : vgxTextureUpload(&im->tex, im->texels, 0);
}

static int load_game(void *user)        /* runs on its own thread */
{
	Game *g = user;
	if (read_png("app0:title.png", &g->title) < 0)
		return -1;
	return vgxSplashCall(make_texture, &g->title);
}

int err = vgxSplashLoad(NULL, load_game, &game);
```

- **vgx is for one thread.** Read and unpack files in the load function, and
  hand everything that calls vgx to `vgxSplashCall`. It runs between two
  frames of the logo. One long call makes the logo stand still for that time.
- **Your load always runs, once,** and `vgxSplashLoad` returns what it
  returned. Without memory for the splash it runs without one.
- `seconds` is the least time the logo is shown, 1.5 if you pass NULL. The
  skip buttons only end what is left of it once the load is done.
- The load function has 256 KiB of stack.

On a real Vita a load of 2.5 to 2.8 seconds took 0.5 to 0.8 more with the
logo, fade included, and the logo kept 60 frames a second. In one run of
seven, where something else seemed to use the GPU as well, it dropped to 40.

## Minimal use

A textured, alpha-blended quad (shaders: vita2d's `texture_v` and
`texture_tint_f`, as in `examples/stage2`):

```c
#include <vgx.h>

typedef struct { float x, y, z, u, v; } Vertex;

vgxInit(NULL);
vgxRenderTarget *screen = vgxGetScreen();
vgxRenderTargetSetClear(screen, VGX_CLEAR_ALL, 0x102040FF, 1.0f);

vgxVertexLayout layout;
vgxVertexLayoutInit(&layout);
vgxVertexLayoutAdd(&layout, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(Vertex, x));
vgxVertexLayoutAdd(&layout, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(Vertex, u));
vgxVertexLayoutSetStride(&layout, 0, sizeof(Vertex));

vgxProgram prog;
vgxProgramInit(&prog, texture_v_gxp, texture_tint_f_gxp, &layout);
vgxProgramSetUniformByName(&prog, VGX_STAGE_VERTEX, "wvp", 16, matrix);
const float tint[4] = { 1, 1, 1, 0.5f };
vgxProgramSetUniformByName(&prog, VGX_STAGE_FRAGMENT, "uTintColor", 4, tint);

vgxTexture tex;
vgxTextureInit(&tex, 64, 64, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_SWIZZLED, VGX_MEM_VRAM);
vgxTextureUpload(&tex, rgbaPixels, 0);

for (;;) {
	vgxFrameBegin();
	vgxFrameDrawOn(screen);

	Vertex *v = vgxFrameAlloc(4 * sizeof(Vertex), 16);
	/* ... fill a triangle strip ... */
	vgxBindProgram(&prog);
	vgxBindTexture(vgxProgramGetSampler(&prog, "tex"), &tex);
	vgxBindVertexBuffer(0, v);
	vgxSetBlendMode(VGX_BLEND_ALPHA);
	vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);

	vgxFrameEnd();
}

vgxFinish();
vgxTextureFree(&tex);
vgxProgramFini(&prog);
vgxFini();
```

Raw `sceGxm*` calls on `vgxGetContext()` still work between
`vgxFrameDrawOn` and `vgxFrameEnd`, as in the cube demo.

### Render to texture

Draw into a texture, then draw that texture on the screen in the same
frame:

```c
vgxTexture rtTex;
vgxRenderTarget *rt;
vgxTextureInit(&rtTex, 256, 128, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_VRAM);
vgxRenderTargetCreateFromTexture(&rt, &rtTex, VGX_TARGET_DEPTH);
vgxRenderTargetSetClear(rt, VGX_CLEAR_ALL, 0x000000FF, 1.0f);

for (;;) {
	vgxFrameBegin();

	vgxFrameDrawOn(rt);          /* scene 1: into the texture */
	/* ... draws, in rt's pixels (256 x 128) ... */

	vgxFrameDrawOn(screen);      /* scene 2: ends scene 1 */
	vgxBindTexture(unit, &rtTex);
	/* ... draw a quad with the texture, v = 0 at its top ... */

	vgxFrameEnd();
}

vgxRenderTargetDelete(rt);
vgxTextureFree(&rtTex);
```

## Cube demo

`vgx_cube.vpk` (title ID `VGXC00001`). Install with VitaShell.
Launched normally it spins until START. Launched by the test relay it draws
120 frames, saves a screenshot and a log, and exits.
Needs only HENkaku/Enso and unsafe homebrew enabled, nothing else.

What you should see: a cube with six differently colored faces (red, green,
blue, yellow, white, magenta) spinning on two axes over a dark blue
background, smooth at 60 fps. Faces should hide each other correctly.
START quits back to LiveArea.

If something is off:

- Black screen or instant crash: init failed. Note what happens.
- Cube upside down or faces showing through each other: viewport or depth
  setup. A photo helps.
- Stutter or tearing: display queue or vsync.

## Shader assembler test

`vgx_cube_swap.vpk` (title ID `VGXC00002`, name "vgx cube swap") is the
same cube, but its fragment shader was edited as text and rebuilt with
gxptool (`examples/cube/shaders/color_swap_f.gxasm`): red and blue are
swapped. It installs next to the normal cube.

What you should see, compared with `vgx_cube.vpk`:

- Front face: blue instead of red.
- Right face: orange instead of blue.
- Left face: light sky blue instead of yellow.
- Green, white and magenta faces look almost the same.
- Same dark blue background (the clear pass uses its own shader).

If it matches, libgxm accepted a hand-assembled shader with its old GUIDs,
and our reading of the pack instruction's channel selector is right. If the
cube looks exactly like the normal one, or the app fails where the normal
one works, note which, since each points at a different unknown.

## Shader test pack

`vgx_shadertest.vpk` (title ID `VGXT00001`) runs 18 self-checking GPU
tests: two controls with vita2d's compiled shaders, then ten shaders written
as text in `examples/shadertest/shaders/` and built by gxptool (f32 and f16
math, mad, dot products, rcp/rsq/exp/log, test and predicated move, bit
operations, a dependent texture read, new GUIDs), then three shaders written
from scratch in gxptool's short form (a fragment shader as GXP 1.5 and 1.4,
and a vertex shader), whose uniforms the app sets by name, then a discard test
(ClassiCube's alpha test), then two probes that rerun hardware run 1's
failing shaders to check why they failed. Each test reads its tile
back and compares it with colors worked out on the CPU. How to run it and
what each tile should look like: `docs/testing.md`.

## vcg test pack

`vgx_vcgtest.vpk` (title ID `VGXV00001`) runs 18 self-checking tests
and a run 6 replay probe on fragment shaders built by vcg, checking every
pixel: a Sony-compiled control, the M1 targets,
swizzles, literals, saturate and clamp, subtraction, lerp, mad, a texcoord
used as a value, inlined helpers, f16 output ops and two textures. Each
settles one guess vcg makes about the hardware. How to run it:
`docs/testing.md`.

## Stage 3 bench: vgx against vitaGL

`examples/bench` draws the same scenes through vgx
(`vgx_bench.vpk`, title ID `VGXB00001`) and through vitaGL
(`vgl_bench.vpk`, `VGXB00002`), with the same frame-time logging, to
measure what vgx saves over vitaGL. The scenes are what small homebrew
draws: an empty frame, 1,000 and 10,000 sprites in one batch, 2,000
sprites drawn one at a time, 500, 1,000 and 2,000 textured cubes each
drawn with its own matrix and tint, and 500 cubes under 2,000 sprites.
On a Vita (hardware runs 14 and 15) both builds draw identical pictures.
Frame times are within about 3% where the GPU is the limit; with one draw
per sprite vgx takes 11.0 ms a frame against vitaGL's 14.5 ms, and vgx
uses 23% to 47% less CPU time in every scene with drawing. Full table:
`docs/testing.md`. Since hardware run 16, vgx skips setting programs,
vertex streams and textures that the last draw already set, and the bench
times its draw loops on their own: a cube draw costs vgx 2.39 µs of CPU
against vitaGL's 4.7 µs, and a single sprite 3.58 against 7.23 µs (that
one includes writing its 4 vertices). At 2,000 cubes vgx's frame went
from 11.65 to 11.19 ms. Both builds
use the same three vcg shaders (vitaGL loads them with `glShaderBinary`, so
it needs no runtime shader compiler), the same texture and state, vsync off
and two display buffers. Each API is used the usual way: vgx writes sprite
vertices straight into per-frame GPU memory, the vitaGL build uses
client-side arrays that vitaGL copies. No open-source vitaGL homebrew with
a license that lets the port live in this repository was found (the small
ones are GPL ports or don't use vitaGL), so the bench is our own zlib code
written to look like a typical vitaGL app; porting a real game is still
open. The vitaGL build links VitaSDK's vitaGL package (LGPL-3.0) and is a
comparison tool only, never shipped with vgx. Scenes 10 to 14 (vgx only)
draw sprites and text through vgx2d, one call per sprite; scenes 10 to 12
draw the same sprites as scenes 2 to 4, so their pictures must match
byte for byte; in run 17 they did. How to run it: `docs/testing.md`.

## Maths test pack

`examples/mathtest` builds `vgx_mathtest.vpk` (title VGXM00001):
the CPU checks of every C and NEON
function against double references, a render check (400 cubes drawn
from C matrices and from NEON matrices must give the same frame), and C
against NEON timings for each function. Guide and test list:
`docs/testing.md`. The checks themselves are in
`examples/mathtest/mathcheck.c`, plain C, which `tests/host` also runs.

## 2D test pack

`vgx_sprite2d.vpk` (title ID `VGXD00001`) runs 20 self-checking
tests of vgx2d: rectangles with exact edges, alpha blending, whole
textures and source rectangles, tint, sprite sheet cells with margin and
spacing, flips, 90 and 45 degree rotation, scale about an origin, lines,
text checked against the font's own texels at 1x and 2x, measured text,
3,072 rectangles in one draw, 12,000 quads split into two draws and
texture switches, 2D mixed with a raw vgx draw and a scissor change in
order, 2D into a texture target, add and multiply blending, a gradient
quad and a linear filtered texture. It passed 20 of 20 on a Vita in
hardware run 17 (and on the PC against a software stand-in for the GPU,
`tests/host/sim2d.c`). How to run it: `docs/testing.md`.

## vcg vertex test pack

`vgx_vcgvert.vpk` (title ID `VGXW00001`) runs 23 self-checking tests
on vertex shaders built by vcg: a Sony-compiled control, the 17 vertex
shaders of the test set rebuilt from Cg, and five more for output gaps,
constant outputs, `mul(matrix, vector)`, reciprocal and frac, and
negation. Each is drawn with a small vcg fragment shader that shows its
outputs as a color, and every pixel is checked. How to run it:
`docs/testing.md`.

## Render to texture test pack

`vgx_rtt.vpk` (title ID `VGXR00001`) runs 11 self-checking tests of
offscreen render targets: orientation and row stride, clear with alpha,
targets with and without depth, a chain of targets in one frame (one in
RAM), keeping texels without a clear, a size off the tile grid, the screen
drawn before a target, an RGB565 target, error codes, state reset when
switching targets, and a 960x544 target. Each checks the texels the GPU
wrote and the screen where they were drawn. How to run it:
`docs/testing.md`.

## Stage 2 test pack

`vgx_stage2.vpk` (title ID `VGXS00001`) runs 15 self-checking tests
of the stage 2 API, using only vgx calls and vita2d's compiled shaders:
index and array draws, per-frame memory, uniforms by name, linear,
swizzled and RGB565 textures, bilinear filtering, four blend modes, depth,
cull, scissor and viewport. How to run it: `docs/testing.md`.

Build the swap cube yourself with:

```sh
cmake -S . -B build-swap -DCUBE_FRAGMENT_SHADER=$PWD/examples/cube/shaders/color_swap_f.gxp \
  -DCUBE_TITLEID=VGXC00002 "-DCUBE_APP_NAME=vgx cube swap"
cmake --build build-swap
```
