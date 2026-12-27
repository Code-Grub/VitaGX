<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/logo-dark.png">
    <img src="docs/logo-light.png" alt="Vita GX" width="600">
  </picture>
</p>

<p align="center"><b>Open graphics layer for GXM</b></p>

A thin, native C graphics library for the PS Vita that talks to GXM
directly, in the spirit of Citro3D on the 3DS. It replaces vitaGL for
homebrew that wants speed and control without an OpenGL layer in the way,
and it comes with the open shader tools the Vita never had: an offline
GXP assembler (`gxptool`) and a compiler for a subset of Cg (`vcg`), so
building shaders needs no Sony files at all.

The name reads as "Vita GX", after GXM, the Vita's own graphics API that
vgx sits on. License: zlib.

## Only need the shader compiler?

The shader tools work without vgx, and need nothing of Sony's:

- **On your PC:** `vcg shader.cg -o shader.gxp` makes a shader any GXM
  program can load. Ready built for Windows in each release's
  `vgx-shader-tools` zip; [building them](#build) takes two commands.
- **On the Vita:** `libvcg.a` compiles Cg source while your program runs.
- **For vitaGL ports:** link `vcgshark vcg` where you have `vitashark
  SceShaccCgExt SceShaccCg_stub`. Your players no longer need
  `libshacccg.suprx`. [How, and what is missing](docs/porting.md#keeping-vitagl).

vcg knows a part of Cg, not all of it: see [Limits](#limits-and-known-gaps).

## Features

- **Core:** GPU memory, GXM set-up and shut-down, a double-buffered
  display queue with vsync control, an S8D24 depth buffer, fast clears and
  a frame API with a GL-style viewport.
- **Drawing (Citro3D style):** GPU buffers and per-frame scratch memory,
  vertex layouts matched to shaders by name, programs with uniforms and
  samplers found by name, linear and swizzled textures, blend modes,
  depth, culling, viewport and scissor kept as state until changed, and
  `vgxDrawArrays` / `vgxDrawElements`. Raw `sceGxm*` calls still work
  in between.
- **Compressed textures:** DXT1, DXT3 and DXT5 at any size, uploaded as a
  DDS file stores them. Passed on a Vita (run 38).
- **Palette textures:** 16 or 256 colors, at an eighth or a quarter of the
  memory of RGBA8, and one texture can be drawn in many palettes. Passed
  on a Vita (run 47).
- **GPU memory:** small allocations share memory blocks, so a game can
  have thousands of small textures and buffers. Passed on a Vita (run 40).
- **Mipmaps:** full or partial chains for every texture format, DXT
  included, uploaded level by level or averaged from level 0; trilinear
  filtering and a level bias. Passed on a Vita (run 39).
- **Stencil:** test, masks and operations for both faces or each its own,
  on the screen and on texture targets with depth. 2D draws go through it
  too. Passed on a Vita (run 36).
- **MSAA:** smooth edges at 2 or 4 samples per pixel, on the screen and on
  texture targets, with depth and stencil per sample. Passed on a Vita
  (run 44).
- **Render to texture:** draw into a texture and use it in the same frame,
  as many times as you like: ping-pong effects, or away from the screen
  and back. Passed on a Vita (run 50).
- **Speed switches (hardware runs 25 and 26):** `vgxSetUniformSkip` (on
  by default) stops re-uploading shader values that didn't change, and
  `vgxSetBatching` (opt-in) joins small draws that change nothing in
  between into one GPU draw, backing off when nothing joins. Both give the
  same picture as plain draws. A
  profiler (CMake option `VGX_PROFILE`) shows frame time, GPU wait, draw
  counts and skipped uploads on screen; without the option it isn't in
  the library at all.
- **vgx2d:** batched sprites, sprite sheets, rectangles, lines, colored
  quads and bitmap text with a built-in 8x16 font. Up to 10,000 quads go
  to the GPU in one draw, and 2D and 3D draws mix in order.
- **Optional splash:** call `vgxSplashRun(NULL)` after `vgxInit` to show
  the Vita GX logo in 3D, lit and spinning, for about 3 seconds (X, O or
  START skip it). Never shown otherwise, and a game that doesn't call it
  has none of it in its file. Passed on a Vita.
- **vgx_math:** vectors, 4x4 matrices and quaternions, with NEON versions
  of everything that works on whole matrices or arrays and a plain C
  fallback.
- **gxptool:** assembles and disassembles `.gxp` shader binaries, and
  writes new shaders from a short text form with every table laid out for
  you. Rebuilds existing shaders byte for byte. Includes a host evaluator
  that runs shaders on your PC.
- **Shaders while the game runs:** `libvcg.a` is vcg for the Vita itself:
  Cg source in, a shader out, in about 9 ms, without `libshacccg.suprx`.
  Any GXM program can use it, with or without vgx. Passed on a Vita (run
  60).
- **For vitaGL ports:** `libvcgshark.a` takes vitaShaRK's place, so a
  vitaGL app runs without `libshacccg.suprx` and compiles most shaders 10
  times faster or more. Passed on a Vita (run 78); see
  [docs/porting.md](docs/porting.md#keeping-vitagl) for how and what is
  missing.
- **vcg:** compiles Cg-style vertex and fragment shaders to `.gxp` on your
  PC. On the Sony-compiled shaders it was checked against, its output is
  the same code or gives the same results.

## Tested on real hardware

Every feature above passed on a PS Vita (firmware 3.65) before it was
called done: 80 hardware runs, and every one of the test apps passes in
full. Highlights:

| | vgx | vitaGL |
|---|---|---|
| CPU cost of one textured cube draw | 2.39 µs | about 4.7 µs |
| One sprite with its 4 vertices | 3.58 µs | 7.23 µs |
| Frame with 2,000 sprites drawn one at a time | 9.27 ms | 14.83 ms |
| CPU time in scenes that draw | 25% to 64% less | |
| Frame time where the GPU is the limit | up to 3% slower | |

Both builds of the bench draw byte-for-byte identical pictures. The CPU
time vgx saves is time a game gets back; where a scene is limited by the
GPU rather than the CPU, vgx is not faster than vitaGL, and in the bench
it is 1 to 3% slower (run 28; moving its buffers, textures, rings or
depth into VRAM as vitaGL does made no difference). A NEON
4x4 matrix multiply takes 260 ns against 1,322 ns in C. Full results,
and the hardware quirks the runs uncovered: `docs/hardware-results.md`.

## Build

You need [VitaSDK](https://vitasdk.org) with `VITASDK` set and
`$VITASDK/bin` on your `PATH`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
```

This builds `build/libvgx.a` and every example as a `.vpk`.

If vita-elf-create fails with no message (exit code 127, or 0xC0000374
on Windows), it is a VitaSDK bug, not your code: when a program's code
ends less than about 2 KiB before a 64 KiB boundary, there is no room
for the module information vita-elf-create adds, and it crashes. Any
change in code size moves the boundary; linking with
`-Wl,--gc-sections` is the quickest. Add
`-DVGX_BUILD_EXAMPLES=OFF` to build the library alone. Headers are in
`include/`: `vgx.h`, `vgx2d.h`, `vgx_math.h`.

The shader tools build with plain CMake and any C99 compiler (GCC, Clang
or Visual Studio), no VitaSDK needed. Each release also has them ready
built for Windows, in a zip of their own. To build them:

```sh
cmake -S tools/gxptool -B build-gxptool && cmake --build build-gxptool
cmake -S tools/vcg -B build-vcg && cmake --build build-vcg
```

### Tests on your PC

No Vita needed. Each runs with `ctest`:

| Suite | Tests | What it checks |
|---|---|---|
| `tools/gxptool` | 70 | assembling, disassembling and evaluating shaders |
| `tools/vcg` | 430 | compiling, comparing with Sony output, running shaders |
| `tests/host` | 18 | the draw path, batching, vgx2d and test packs against a stand-in GXM |

```sh
cmake -S tests/host -B build-host -DVITASDK=$VITASDK
cmake --build build-host && ctest --test-dir build-host
```

## Quick start

A frame with 2D on it:

```c
#include <vgx.h>
#include <vgx2d.h>

int main(void)
{
	vgxInit(NULL);
	vgx2dInit();
	vgxRenderTargetSetClear(vgxGetScreen(), VGX_CLEAR_ALL, 0x102040FF, 1.0f);

	for (;;) {
		vgxFrameBegin();
		vgxFrameDrawOn(vgxGetScreen());
		vgx2dDrawRect(10, 10, 220, 40, VGX2D_RGBA(40, 40, 60, 255));
		vgx2dDrawText(NULL, 20, 22, 1.0f, VGX2D_WHITE, "Hello Vita");
		vgxFrameEnd();
	}
}
```

A textured quad with your own shaders:

```c
typedef struct { float x, y, z, u, v; } Vertex;

vgxVertexLayout layout;
vgxVertexLayoutInit(&layout);
vgxVertexLayoutAdd(&layout, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(Vertex, x));
vgxVertexLayoutAdd(&layout, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(Vertex, u));
vgxVertexLayoutSetStride(&layout, 0, sizeof(Vertex));

vgxProgram prog;
vgxProgramInit(&prog, texture_v_gxp, texture_f_gxp, &layout);
vgxProgramSetUniformByName(&prog, VGX_STAGE_VERTEX, "wvp", 16, matrix);

vgxTexture tex;
vgxTextureInit(&tex, 64, 64, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_SWIZZLED, VGX_MEM_VRAM);
vgxTextureUpload(&tex, rgbaPixels, 0);

/* each frame, between vgxFrameDrawOn and vgxFrameEnd: */
Vertex *v = vgxFrameAlloc(4 * sizeof(Vertex), 16);
/* ... fill a triangle strip ... */
vgxBindProgram(&prog);
vgxBindTexture(vgxProgramGetSampler(&prog, "tex"), &tex);
vgxBindVertexBuffer(0, v);
vgxSetBlendMode(VGX_BLEND_ALPHA);
vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
```

If you'd like to show the Vita GX logo when your game starts, call the
splash after `vgxInit` (it needs `SceCtrl_stub` for the skip buttons):

```c
#include <vgx_splash.h>

vgxInit(NULL);
vgxSplashRun(NULL);             /* about 3 seconds */

vgxSplashParams sp;             /* or with your own settings */
vgxSplashParamsDefault(&sp);
sp.style = VGX_SPLASH_SETTLE;
vgxSplashRun(&sp);
```

`vgxSplashParams` sets the length, the style (`VGX_SPLASH_SPIN`, the default,
keeps turning; `VGX_SPLASH_SETTLE` spins in and stops facing you), the skip buttons,
the background colour and a per-frame callback for loading work. The
mesh is made offline from the logo by `tools/splash/logo2mesh.py`.

More: render to texture, maths and each API in detail are in
`docs/details.md`. Working programs are in `examples/`. Moving a game
from vitaGL: `docs/porting.md`.

## Shaders with vcg

Write the shader in Cg, compile it on your PC, and load the `.gxp` with
`vgxProgramInit`. Nothing extra runs on the Vita.

```c
float4 main(float2 vTexcoord : TEXCOORD0,
            float4 vColor : COLOR,
            uniform sampler2D tex,
            uniform float4 uTint) : COLOR
{
	return tex2D(tex, vTexcoord) * vColor * uTint;
}
```

```sh
build-vcg/vcg sprite_f.cg -o sprite_f.gxp
```

Or on the Vita, while the program runs (link `-lvcg`):

```c
#include <libvcg.h>

void *gxp;
char log[512];
if (vcgCompile(source, NULL, &gxp, NULL, log, sizeof(log)) < 0)
	show(log);              /* "shader:12: error: ..." */
```

Or in an app that uses vitaGL or vitaShaRK, by linking `-lvcgshark -lvcg`
instead of `-lvitashark -lSceShaccCgExt -lSceShaccCg_stub`.

What vcg understands:

- **Shaders:** fragment shaders (inputs `TEXCOORD0`-`9`, `COLOR`, `WPOS`)
  and vertex shaders (attributes, `POSITION`, `COLOR`, `TEXCOORD`, `PSIZE`,
  `CLP0`-`7` outputs), with inputs and outputs one by one, in structs or as
  globals.
- **Types:** `float` to `float4`, matrices, structs, arrays, `sampler2D`,
  and `bool` / `int` values. `half` and `fixed` are accepted and computed
  as float.
- **Code:** the usual operators, swizzles and constructors, `if`/`else`,
  `?:`, comparisons, `&&`/`||`/`!`, `for`/`while`/`do` loops with a count
  known at compile time, `break`, `continue`, `return` inside `if`,
  `discard`, helper functions (inlined, several may share a name) with `out` and `inout` parameters,
  `static` globals the shader can write, and the
  preprocessor (`#define`, `#if`, `#include` and friends).
- **Built-ins:** `tex2D` (also at computed coordinates), `tex2Dproj`, `tex2Dlod`, `tex2Dbias`,
  `texCUBE` and its two kin, `mul`, `dot`,
  `cross`, `min`, `max`, `clamp`, `saturate`, `lerp`, `step`,
  `smoothstep`, `abs`, `sign`, `frac`, `floor`, `ceil`, `rcp`, `rsqrt`,
  `sqrt`, `exp`, `exp2`, `log`, `log2`, `pow`, `sin`, `cos`, `tan`,
  `asin`, `acos`, `atan`, `atan2`, `fmod`, `trunc`, `transpose`, `normalize`, `length`, `distance`, `reflect`, `any`, `all`, `ddx`,
  `ddy`, `fwidth`.

That covers a good part of what ports are written with: of 281 shaders
from four public Vita ports and vitaGL's samples, 245 compile and give the
same results as their source on the PC. The 200 of them that could be
checked on a Vita were all right there too (run 56).

Anything outside that gives a clear error, not wrong code. The full
language, and how it compiles: `tools/vcg/README.md`. Writing shaders by
hand in gxptool's short form: `tools/gxptool/README.md`.

## Limits and known gaps

- **vcg:** no half-precision maths (computed as float), no loops whose
  count is only known at run time, no arrays of structs as uniforms, no
  textures in vertex shaders, and one color output. Shaders that need the
  hardware's `dual` instruction forms (the LCD3x shader, for one) don't
  compile yet.
- **Library:** no PVRTC textures, and no float or tiled render targets.
  Scissor snaps to a 32 px grid, as GXM's region clip
  does.
- **Porting:** no existing vitaGL homebrew has been ported yet. The bench
  in `examples/bench` is written the way a typical vitaGL app is, and
  `docs/porting.md` maps vitaGL calls to vgx calls.

## Project layout

| Path | What it is |
|---|---|
| `include/`, `src/` | the library |
| `shaders/` | built-in shaders (clear pass, vgx2d) |
| `examples/` | the cube demo, the bench and the test packs |
| `tools/gxptool/` | shader assembler, disassembler and evaluator |
| `tools/vcg/` | Cg-subset shader compiler |
| `tools/fontgen/` | turns a BDF font into the built-in font table |
| `tests/host/` | tests that run on your PC |
| `docs/` | details, porting guide, testing guide, hardware results, design notes |
| `research/` | notes on the GXP format and the shader language plan |

## Credits and licenses

vgx is zlib licensed (`LICENSE`), its built-in shaders included, so a
game that uses only the core owes no notice. The one exception is
vgx2d's default font, Spleen 8x16 (BSD 2-Clause): a game that uses vgx2d
carries it, so include its notice (in `CREDITS.md`). Some examples and
tests use shaders from vita2d (MIT), ClassiCube (BSD 3-Clause) and other
projects; they are not part of the library.
The henkaku wiki's SGX543 page (CC BY) is the basis of gxptool's
instruction tables. No Sony files, no vitaGL code and no GPL code are in
this project. Everything else, with full license texts:
`CREDITS.md`.

Contributions are welcome: see `CONTRIBUTING.md`.
