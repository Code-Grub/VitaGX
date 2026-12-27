# Changelog

## Unreleased

- vcg: arrays indexed by a value the shader works out, as for moving a mesh
  by its bones. Elements of uniform arrays are read from memory; local and
  constant arrays, vectors and matrix rows are chosen from, up to 64. An
  index past the ends gives the element at that end.
- vcg: `tex2Dlod` and `tex2Dbias`, and cube maps: `texCUBE`, `texCUBElod`
  and `texCUBEbias` (GLSL's `texture2DLod`, `textureCube` and so on).
- gxptool: `imad.u16.u32`, `.sampler ... cube`, `load ... at rN`, and the
  GXP 1.5 texture query block for any number of samplers.
- vcg: `ddx`, `ddy` and `fwidth` (GLSL's `dFdx`, `dFdy`).
- vcg: more uniforms than the 128 words instructions reach. Arrays that
  don't fit stay in memory, and the elements a shader uses are loaded from
  there. vitaGL's lighting now works with all eight lights. In gxptool:
  the `ldr` instruction, and `.uniform ... memory` and `load` in the short
  form.
- vcg fix: what leads to a texture read at computed coordinates also runs
  for the pixels just outside a triangle, as in Sony's shaders. Before,
  the mip level along edges could be wrong.
- vcg fix: clip distances (`CLP0` to `CLP7`) are written with the
  instruction that makes the GPU clip. With a plain move the result was
  right only now and then.
- vcg fix: a single `float` uniform after one `float3` compiles.
- vcg compiles long shaders about three times faster.
- Of the 281 port shaders, 245 now compile and match their source.
- vitaGL without Sony's compiler: `libvcgshark.a` offers vitaShaRK's
  functions, done by vcg. Link `vcgshark vcg` instead of `vitashark
  SceShaccCgExt SceShaccCg_stub`, with no change to the code, and the app
  no longer needs `libshacccg.suprx`. vitaGL's fixed functions (textures,
  fog, alpha test, clip planes, lights) and a program's own GLSL and Cg
  drew the same as with Sony's compiler, 37 of 37 pictures (run 78). An
  ordinary shader takes 6 to 20 ms to compile there, Sony's compiler 160
  to 250 ms. Lighting takes longer: 1.4 s with eight lights, against 0.7. New test
  program in `examples/vcgshark`, built when vitaGL is installed.
- vcg compiles what vitaGL writes. New:
  - functions with the same name and different parameters, and any number
    of functions;
  - inputs and outputs as globals (`varying in`, `varying out`);
  - clip distances, `CLP0` to `CLP7`, also as an array;
  - arrays of textures, `tex2Dproj`, `int` uniforms;
  - `##` in macros, and `&`, `|`, `^`, `~`, `<<`, `>>` in `#if`;
  - `TEXCOORD0_HALF`, `COLOR0_CENTROID` and the like, read as the plain
    semantic;
  - `discard` in a shader that reads textures at computed coordinates;
  - functions that are never called may hold what vcg doesn't know.
- vcg fixes: a macro's arguments are used as written, as in C; before,
  they were put in brackets. A `discard` that every pixel reaches draws
  nothing; it drew black.
- `vcgOptions` has `params`: a list of the uniforms and samplers a shader
  uses with their types, such as `float4x4 uMvp`.
- vcg on the Vita: `libvcg.a` and `libvcg.h` compile Cg source while a
  program runs, without Sony's `libshacccg.suprx` and without needing the
  rest of vgx. `vcgCompile` gives the same bytes as the command on a PC,
  returns errors as text with line numbers, also when memory runs out, and
  leaves nothing allocated. New test pack `vgx_vcglib.vpk` (VGXY00001), 4
  of 4 on the Vita (run 60); 229 shaders of public ports also came out the
  same there as on the PC (run 59). A shader takes 9 ms on average.
- vcg is faster with long shaders: the slowest of those takes 0.9 s on the
  Vita, not 8 s.
- vcg compiles shaders the way ports write them. Of 281 shaders from four
  public ports and vitaGL's samples, 228 now compile and match their
  source, up from 9 (runs 51 to 56). New:
  - inputs and outputs in structs, an entry function that returns a struct
    or a color of fewer than four components, and the color as an `out`
    parameter;
  - structs, matrices and arrays as values: built, copied, passed,
    returned, indexed by constants and loop counters, `mul` of two
    matrices, `transpose`;
  - `out` and `inout` parameters, functions that return nothing,
    prototypes, and `static` globals the shader writes;
  - whole numbers known only at run time, with `%`, `&`, `<<` and `>>`, and
    whole number division (`7 / 2` is 3, as in Cg);
  - `asin`, `acos`, `atan`, `atan2`, `fmod` and `trunc`;
  - several textures without asking for GXP 1.4, and more than one read at
    computed coordinates;
  - vertex shaders use `r` registers when `i0`-`i2` run out;
  - names like `position` for an attribute, every attribute semantic, and
    texture coordinates of one and three components.
- Lines and points: vgx now sets the polygon mode GXM has for each. Points
  didn't show at all before. A vertex shader for points must write
  `PSIZE`, or the GPU makes up a size.
- New test pack `vgx_vcgports.vpk` (VGXQ00001), 47 shaders with inputs and
  answers worked out from their source on the PC (`hwcases` in
  `tools/vcg`), all right on the Vita (run 57).
- A frame can draw on the same target more than once, the screen included:
  `vgxFrameDrawOn` no longer returns `VGX_ERROR_TARGET_USED`. Coming back
  to a target clears it again unless `vgxRenderTargetSetClear` says not
  to; depth and stencil always start over. The screen's picture is queued
  for display by `vgxFrameEnd`, not when its scene ends. Three tests more
  in `vgx_rtt.vpk`, 14 of 14 on the Vita (runs 49 and 50).
- Palette textures: `SCE_GXM_TEXTURE_FORMAT_P4_ABGR` (16 colors) and
  `P8_ABGR` (256) through `vgxTextureInit` and the upload functions,
  linear or swizzled, with mipmaps. `vgxTextureUploadPalette` fills a
  texture's palette, and `vgxTextureUsePalette` draws it with another.
  `vgxTexture` gains `palette` and `paletteSize` at its end. New test pack
  `vgx_palette.vpk` (VGXO00001), 9 of 9 on the Vita (run 47).

## 0.2.0

Changes that may need an edit in your code:

- `vgxInit` no longer shows the start-up splash, and
  `vgxInitParams.noSplash` is gone: delete the line that sets it. To show
  the splash, call `vgxSplashRun(NULL)` after `vgxInit`. Games that don't
  no longer have its 21 KiB in their file. `vgxGetFrameCount` counts the
  splash's frames.
- `vgx_test.h` is no longer part of the library or installed. It only
  served vgx's own test apps and lives in `examples/common` now.
- `VGX_VERSION_MAJOR` and `VGX_VERSION_MINOR` give the release's number.
  0.1.0 said 0.4 there.

New:

- Stencil: `vgxSetStencilTest`, `vgxSetStencilFunc` and `vgxSetStencilOp`,
  for both faces or one, on the screen and on targets made with
  `VGX_TARGET_DEPTH`. The stencil buffer starts every scene at 0.
  New test pack `vgx_stencil.vpk` (VGXN00001), 13 of 13 on the Vita
  (run 36).
- DXT1, DXT3 and DXT5 textures (`SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR`,
  `UBC2_ABGR`, `UBC3_ABGR`) through `vgxTextureInit` and
  `vgxTextureUpload`, at any size. `vgxTexture` gains `blockW`, `blockH`
  and `blockBytes` at its end. New test pack `vgx_dxt.vpk` (VGXU00001),
  15 of 15 on the Vita (run 38).
- Mipmaps: `vgxTextureInitMips`, `vgxTextureUploadLevel`,
  `vgxTextureGenerateMips` and `vgxTextureSetLod`, for uncompressed and
  DXT textures. `vgxTexture` gains `mipCount` at its end. New test pack
  `vgx_mipmap.vpk` (VGXI00001), 17 of 17 on the Vita (run 39).
- `vgxAlloc` shares kernel memory blocks between small allocations, which
  used to take at least 4 KiB (RAM) or 256 KiB (VRAM) each and were limited
  to 512 in all. Allocations are aligned to 64 bytes now, not to 4 KiB or
  256 KiB, and still filled with zeros. New `vgxGetMemStats`. New test pack
  `vgx_memtest.vpk` (VGXA00001), 6 of 6 on the Vita (run 40).
- MSAA: `vgxInitParams.multisample` smooths edges on the screen (2X or
  4X), and `VGX_TARGET_MSAA_2X` and `VGX_TARGET_MSAA_4X` do it for texture
  targets, each target on its own. Programs work on every target as they
  are; `VGX_PROGRAM_VARIANTS` is 18 now, not 6, so all six blend settings
  still fit in each mode. Rebuild everything that includes `vgx.h`:
  `vgxInitParams` and `vgxProgram` grew. New test pack `vgx_msaa.vpk`
  (VGXE00001), 14 of 14 on the Vita (runs 43 and 44).
- vcg: `sin`, `cos` and `tan`, in fragment and vertex shaders. A function
  of the same name in the shader still goes first. Two tests more in
  `vgx_vcgflow.vpk` (20 of 20) and one in `vgx_vcgvert.vpk` (24 of 24, runs
  41 and 42).
- vcg: the same shader comes out whichever C compiler vcg was built with.
  Built with Clang, it wrote some instructions in another order than built
  with GCC (`cross`, `min`, `max`, `clamp`, `distance`, `step`,
  `smoothstep`, comparisons and `?:`); both were correct.
- Host tests: texture memory, block order and mip levels, the DXT, mipmap and MSAA packs, stencil state, scene clears on the real `vgx_core.c`, and the
  stencil pack on the software GPU. `simflow_vcgflow` links again (it
  lacked a stand-in for `vgxInitParamsDefault`).

## 0.1.0

The first public version. Every item below passed on a PS Vita
(firmware 3.65); `docs/hardware-results.md` has the runs. The whole
release build passed once more in runs 33 and 34.

License: zlib, the library's built-in shaders included (its clear pass
uses vgx's own shaders, built by vcg), so a game that uses only the core
owes no notice. vgx2d's default font is Spleen 8x16 (BSD 2-Clause); some
examples and tests use shaders from vita2d (MIT), ClassiCube (BSD
3-Clause) and others. `CREDITS.md` lists them with their license texts.

### Library (`libvgx.a`)

- Core: GPU memory (RAM, CDRAM, vertex and fragment USSE), GXM set-up and
  shut-down, double-buffered display queue with vsync control, screen
  render target with S8D24 depth and stencil, clears, and a frame API
  with a GL-style viewport.
- Drawing: GPU buffers and per-frame scratch memory, vertex layouts
  matched by attribute name, programs with uniforms and samplers by name
  and one fragment variant per blend setting, linear and swizzled
  textures with filter and wrap, state kept until changed (blend, depth,
  cull, viewport, scissor), `vgxDrawArrays` and `vgxDrawElements`.
- Render to texture into RGBA8, RGB565, BGR565, RGBA4444 and RGBA5551
  textures, with or without depth, several targets per frame.
- Draw state cache: programs, vertex streams and textures that the last
  draw already set are skipped. A cube draw costs 2.39 µs of CPU.
- vgx2d: batched sprites, sprite sheets, rectangles, lines, colored quads,
  bitmap text, custom fonts from a glyph grid, and the built-in Spleen
  8x16 font.
- vgx_math: vectors, matrices and quaternions with NEON and C versions;
  each function uses whichever measured faster on the Vita.
- Start-up splash (`vgx_splash.h`), shown by `vgxInit` unless
  `vgxInitParams.noSplash` is set: the Vita GX logo extruded
  into 3D (`tools/splash/logo2mesh.py`), lit per pixel by vcg-built
  shaders, spin or settle style, skippable, with a per-frame callback,
  anti-aliased (drawn at 2x and filtered down), about 21 KiB. The
  controller's sampling mode is put back when it ends. Test app `vgx_splash.vpk`
  (VGXL00001). Passed 5 of 5 on the Vita (Dec 23).
- `vgx_test.h`: a small harness the test apps use to log, take
  screenshots and report results.

### Speed

- `vgxSetBatching` (off by default): small triangle draws (lists, strips,
  fans) with nothing changed in between become one GPU draw (run 26: 28
  to 42% less CPU per frame where draws join). After 8 draws that went out
  alone it backs off, so it costs within 1% where nothing joins. Limits:
  `vgxSetBatchLimits`.
- `vgxSetUniformSkip` (on by default): a draw with the same program as
  the one before and no new uniform values reuses the last upload. Run 26:
  12 to 21% less CPU per frame when values repeat, within 1% when they
  change every draw.
- Profiler (CMake option `VGX_PROFILE`, off by default): `vgxProfileGet`
  and an on-screen overlay (`vgxProfileShowOverlay`) with frame time, GPU
  wait, draw calls against GPU draws, and uniform uploads.
- `vgxInitParams.ringMemory` and `frameMemory`: put the GPU ring buffers
  and per-frame memory in RAM (default) or VRAM. Runs 28 to 30: the same
  speed either way in every bench scene.
- State calls that set what is already set (same program, texture, blend,
  depth, cull) no longer count as a change.

### Tools

- gxptool: `.gxp` reader and writer, disassembler and assembler
  (byte-for-byte round trips), short-form shaders written from scratch,
  a host evaluator, and checks that refuse register reads, scheduling
  gaps and phase tables the hardware gets wrong.
- vcg: Cg-subset compiler for fragment and vertex shaders, with
  comparisons, `if`/`else`, unrolled loops, `discard`, texture reads at
  computed coordinates and the common maths built-ins.
- fontgen: BDF to C table for vgx2d fonts.
- gxptool and vcg read shader sources with Windows (CR LF) or Unix line
  endings, and build with GCC, Clang or Visual Studio. Windows builds come
  with each release.

### Examples and test packs

- Cube demo, bench (vgx and an optional vitaGL build for comparison), and
  self-checking test packs for shaders, stage 2, render to texture, vcg
  fragment, vcg vertex, vcg control flow, vgx2d, maths, the speed
  features (with and without the profiler) and the splash.

### Known gaps

- vcg: half-precision maths, `sin`/`cos`/`tan` (in 0.2.0), run-time loop counts,
  arrays, textures in vertex shaders, `dual` instruction forms (LCD3x),
  and `discard` with a computed texture read in the same shader.
- Library: stencil (in 0.2.0), mipmaps (in 0.2.0), compressed textures (in 0.2.0), MSAA (in 0.2.0), a sub-allocator (in 0.2.0).
