# Changelog

## Unreleased

- `vgxSplashLoad` shows the splash while the game loads, in place of a black
  screen: the game's load function runs on a thread of its own, and what
  needs vgx goes through `vgxSplashCall`. Only for games that call it.
- `examples/starter`: a small program to copy and make a game or port from,
  with a picture, its own shaders and a build file that needs nothing else.
  It shows the splash while it loads; one line turns that off.

## 0.5.1

- The profiler shows the real CPU, bus, GPU and crossbar clocks.
  `vgxProfileExpectClocks` tells it what the game set, and the overlay warns
  when a clock is lower, as an overclocking plugin can make it.
- The profiler says when something outside the game seems to use the GPU at
  every refresh of the screen (`gpuSharedMs`), in steady scenes.
- Fixed: the profiler's GPU wait left out the display queue, where a game
  that shows every frame waits, and counted that time as CPU time.
- A vgx built with `VGX_PROFILE` needs `ScePower_stub`.
- vcg: `acos` and `asin` in pixel shaders take about half the instructions
  and are right to 0.000006. A `dot` with an axis, such as
  `dot(n, float3(0, 0, 1))`, takes none.
- vcg: `smoothstep(t - w, t + w, x)`, the usual smooth edge, takes up to five
  instructions fewer, and a division by a `length` or `sqrt` times a constant
  two fewer. Nothing is moved into lanes of a vector that are never read.
  With the shorter `acos`, two shield shaders of Jazz2 take 17% and 20% less
  time, within 1% of Sony's.
- gxptool: `asm` and `eval` refuse a `br` that lands outside the program, also
  just behind the last instruction. A hand-written shader with one crashed
  the GPU. vcg never makes such a jump.

## 0.5.0

- vcg: an `if` whose condition differs from pixel to pixel also jumps over
  the side a pixel doesn't need, when that saves enough. Shaders with much to
  skip take down to a fifth of the time.
- gxptool: `.pixel_jumps` for programs whose pixels take different ways.
  `asm` refuses `syncstart` without it, and a texture read, `dsx` or `dsy`
  after a jump without `syncstart`: both crashed the GPU.
- vcg: `atan2`, `atan`, `asin` and `acos` take about a third fewer
  instructions in pixel shaders, right to 0.00002.
- vcg: `floor` takes one instruction in pixel shaders, not two.
- vcg: a constant that is an instruction's second operand is read in place,
  and two constants share a pair of registers. Pixel shaders with many
  settings and constants that didn't fit before now compile.
- vcg: fewer instructions after a jump.
- vcg: shorter pixel shaders. The last operation writes the color, vectors are
  put together in place, brightness sums are dot products, `uv + (-s.x, s.y)`
  is one instruction, blends load their first color once, slopes and
  coordinates take fewer moves, and a `nop` after every texture read is gone.
  Palette lookups are as fast as with Sony's compiler.
- `tools/vcg/tests/fuzz_ifs.py`: random shaders full of ifs, compared with
  their source.

## 0.4.0

- vcg: arrays of structs as uniforms, `instances[i].color`, up to 64 KB,
  with the parameter names and layout of Sony's compiler. Jazz2's batched
  shaders compile. The one with 585 instances takes 0.31 s on the Vita,
  Sony's compiler 1.6 s.
- vcg: large shaders, such as pixel art scalers and ambient occlusion. One
  that doesn't fit is compiled again with more room, and in an order that
  keeps fewer values at once. Programs of up to 3,400 instructions were right
  on the Vita. Two of Jazz2's scalers take 0.9 s to compile there, Sony's
  compiler 16 and 18 s; the largest shaders take 2 to 8 s and up to 14 MB
  while they compile.
- 279 of 281 shaders from ports compile and match their source, up from 245.
  (Five of those are Max Payne's, which the survey now fills in as the game
  does.)
- vcg: pixel shaders take about a third fewer instructions: one for a dot
  product or for `a * b + c`, none for a minus, an `abs` or reading a uniform.
  A full game with its own shaders, Jazz2, now needs 5 to 7% more time for a
  frame than on Sony's compiler.
- vcg: an `if` on uniforms jumps over the side that isn't needed.
- vcg: up to four comparisons in one instruction (`cmov`).
- vcg: blurs run at half precision.
- vcg: gives up on a shader that doesn't fit after 3 s on the Vita, not 17.
- vcg: vertex shaders work out a repeated `int(i)` or `?:` once.
- Pixel shaders can read 16 textures, up from 4. Before, `vgxBindTexture`
  ignored units 4 and up, and drawing with a shader that read one crashed
  the whole Vita.
- A draw returns -1 when its shader reads a texture unit with nothing bound,
  which crashed the Vita too. Programs that set textures with raw GXM calls,
  after `vgxGetContext` or `vgxInvalidateState`, are not checked.
- gxptool: `.structs` in the short form.
- `examples/showcase`: four scenes with shadows, a mirrored floor, 2D and glow.
- A shorter README with screenshots; the splash and vita-elf-create notes are
  in `docs/details.md`.

## 0.3.1

- vcg: `clamp`, `saturate` and `smoothstep` apply the upper limit first, as
  Cg defines `clamp` and Sony's compiler does. It matters when a result is
  not a number: vitaGL's lighting computes `pow(0, 0)` when a game leaves
  the shininess at 0, and some lit surfaces came out black. Affects 0.3.0,
  shaders built on a PC included.
- vcg: `pow` takes the absolute value of its base, as Sony's compiler does.
- `vcg --eval` also tries inputs that are exactly 0.
- `VGX_VERSION_PATCH` in `vgx.h`.
- A full game, Nanosaur, runs on vitaGL with vcg and draws the same as with
  Sony's compiler (run 81).

## 0.3.0

Changes that may need an edit in your code:

- Rebuild everything that includes `vgx.h`: `vgxTexture` gains `palette`
  and `paletteSize` at its end.
- `vgxFrameDrawOn` can come back to a target the frame has drawn on, the
  screen included, and no longer returns `VGX_ERROR_TARGET_USED`. Coming
  back clears the target again unless `vgxRenderTargetSetClear` says not
  to; depth and stencil always start over. The screen's picture is queued
  for display by `vgxFrameEnd`, not when its scene ends.
- A vertex shader that draws points must write `PSIZE`, or the GPU makes up
  a size. Points didn't show at all before.

Shaders without Sony's compiler:

- vcg on the Vita: `libvcg.a` and `libvcg.h` compile Cg source while a
  program runs, without `libshacccg.suprx` and without the rest of vgx.
  `vcgCompile` gives the same bytes as the command on a PC, returns errors
  as text with line numbers, also when memory runs out, and leaves nothing
  allocated. `vcgOptions.params` lists the uniforms and samplers a shader
  uses with their types.
- vitaGL on vcg: `libvcgshark.a` offers vitaShaRK's functions. Link
  `vcgshark vcg` instead of `vitashark SceShaccCgExt SceShaccCg_stub`,
  with no change to the code. vitaGL's fixed functions and a program's own
  GLSL and Cg drew the same as with Sony's compiler, 37 of 37 pictures
  (run 78). Most shaders take 6 to 36 ms to compile, Sony's compiler 160
  to 250 ms; with eight lights it is 1.4 s, against 0.7. See
  "Keeping vitaGL" in `docs/porting.md`.
- vcg compiles shaders the way ports write them. Of 281 shaders from four
  public ports and vitaGL's samples, 245 compile and match their source,
  up from 9. New:
  - inputs and outputs in structs or as globals (`varying in`, `varying
    out`), an entry function that returns a struct or a color of fewer than
    four components, and the color as an `out` parameter;
  - structs, matrices and arrays as values, `mul` of two matrices,
    `transpose`;
  - arrays indexed by a value the shader works out, as for moving a mesh by
    its bones;
  - functions with `out` and `inout` parameters or no result, prototypes,
    several functions with one name, and `static` globals the shader writes;
  - whole numbers known only at run time, with `%`, `&`, `<<`, `>>` and
    whole number division (`7 / 2` is 3, as in Cg), and `int` uniforms;
  - `asin`, `acos`, `atan`, `atan2`, `fmod`, `trunc`, `ddx`, `ddy` and
    `fwidth`;
  - several textures, arrays of textures, more than one read at computed
    coordinates, also with `discard`; `tex2Dproj`, `tex2Dlod`, `tex2Dbias`;
    cube maps with `texCUBE`, `texCUBElod` and `texCUBEbias`;
  - more uniforms than the 128 words instructions reach: arrays that don't
    fit stay in memory;
  - clip distances, `CLP0` to `CLP7`;
  - names like `position` for an attribute, every attribute semantic,
    texture coordinates of one and three components, and `_HALF` and
    `_CENTROID` after a semantic, which change nothing;
  - `##` in macros, and `&`, `|`, `^`, `~`, `<<`, `>>` in `#if`.
- vcg fixes: a macro's arguments are used as written, as in C; before, they
  were put in brackets. A `discard` that every pixel reaches draws nothing;
  it drew black. What leads to a texture read at computed coordinates also
  runs for the pixels just outside a triangle; before, the mip level along
  edges could be wrong.
- gxptool: `ldr` and one form of `imad`, uniforms that stay in memory, cube
  samplers, clip distances, and the GXP 1.5 texture query block for any
  number of samplers.

Library:

- Palette textures: `SCE_GXM_TEXTURE_FORMAT_P4_ABGR` (16 colors) and
  `P8_ABGR` (256) through `vgxTextureInit` and the upload functions,
  linear or swizzled, with mipmaps. `vgxTextureUploadPalette` fills a
  texture's palette, and `vgxTextureUsePalette` draws it with another.
- A frame can draw on the same target more than once (above).
- Lines and points use the polygon mode GXM has for each.

New test apps: `vgx_palette.vpk` (9 tests), `vgx_vcgports.vpk` (65 shaders
against their source) and `vgx_vcglib.vpk` (vcg on the Vita, 4 tests).
`vgx_rtt.vpk` has three more. `examples/vcgshark` is built when vitaGL is
installed.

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
