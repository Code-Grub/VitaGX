<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/logo-dark.png">
    <img src="docs/logo-light.png" alt="Vita GX" width="520">
  </picture>
</p>

<p align="center"><b>A native graphics library and open shader compiler for the PS Vita</b></p>

<p align="center">
  <a href="https://github.com/Code-Grub/VitaGX/releases/latest"><img src="https://img.shields.io/github/v/release/Code-Grub/VitaGX?label=release&color=1e88e5" alt="Latest release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-zlib-1e88e5" alt="License: zlib"></a>
  <a href="docs/hardware-results.md"><img src="https://img.shields.io/badge/tested%20on-PS%20Vita%20hardware-2e7d32" alt="Tested on PS Vita hardware"></a>
</p>

<p align="center">
  <a href="#getting-started">Getting started</a> ·
  <a href="#compiling-shaders">Compiling shaders</a> ·
  <a href="#features">Features</a> ·
  <a href="#performance">Performance</a> ·
  <a href="#documentation">Documentation</a> ·
  <a href="https://github.com/Code-Grub/VitaGX/releases/latest">Download</a>
</p>

Vita GX has two parts. Use either one alone, or both together:

- **vgx** is a small C library that talks to GXM, the Vita's own graphics
  API, directly. It works in the spirit of Citro3D on the 3DS, with no
  OpenGL layer in between.
- **vcg** compiles Cg shaders to `.gxp`, on your PC or on the Vita while your
  program runs. It needs no Sony files and no `libshacccg.suprx`.

| You want to | Start here |
|---|---|
| Write a new game or port on GXM | [Getting started](#getting-started) |
| Compile shaders on your PC | [Compiling shaders](#compiling-shaders) |
| Drop `libshacccg.suprx` from a vitaGL port | [Keeping vitaGL](docs/porting.md#keeping-vitagl) |
| Move a game from vitaGL to vgx | [Porting guide](docs/porting.md) |

## Screenshots

All captured on a PS Vita, from [`examples/showcase`](examples/showcase). Every
shader in it is compiled with vcg.

| | |
|:---:|:---:|
| ![The Vita GX logo and shapes on a mirrored floor](docs/screenshots/shapes.png) | ![A field of 960 cubes](docs/screenshots/field.png) |
| Shadow map, mirrored floor and 4x MSAA | 960 lit cubes with shadows, one draw each |
| ![A lake at night](docs/screenshots/landscape.png) | ![A glowing knot](docs/screenshots/glow.png) |
| 2D with vgx2d | Render to texture, blurred for the glow |

## Getting started

You need [VitaSDK](https://vitasdk.org), with `VITASDK` set and
`$VITASDK/bin` on your `PATH`.

The quickest start is [`examples/starter`](examples/starter), which is in each
[release](https://github.com/Code-Grub/VitaGX/releases/latest) too: copy the
folder, build it, and change it into your game.

To add vgx to a project you have, put its source in it, for example in
`external/vgx`, and add it to your `CMakeLists.txt`:

```cmake
set(VGX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(external/vgx)
target_link_libraries(my_game vgx)
```

A complete program:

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

Next, see [a textured quad with your own shaders](docs/details.md#minimal-use)
or the programs in [`examples/`](examples). To build the library with every
example as a `.vpk`:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
```

Each [release](https://github.com/Code-Grub/VitaGX/releases/latest) also has
the libraries and examples ready built. If `vita-elf-create` stops with no
message, see [Troubleshooting](docs/details.md#troubleshooting).

## Compiling shaders

Write the shader in Cg:

```c
float4 main(float2 vTexcoord : TEXCOORD0,
            float4 vColor : COLOR,
            uniform sampler2D tex,
            uniform float4 uTint) : COLOR
{
	return tex2D(tex, vTexcoord) * vColor * uTint;
}
```

**On your PC.** The result loads in any GXM program:

```sh
vcg sprite_f.cg -o sprite_f.gxp
```

`vcg` comes ready built for Windows in the `vgx-shader-tools` zip of each
release. On other systems it builds with CMake and a C99 compiler, without
VitaSDK:

```sh
cmake -S tools/vcg -B build-vcg && cmake --build build-vcg
```

**On the Vita, while your program runs.** Link `vcg`:

```c
#include <libvcg.h>

void *gxp;
char log[512];
if (vcgCompile(source, NULL, &gxp, NULL, log, sizeof(log)) < 0)
	show(log);              /* "shader:12: error: ..." */
```

**In a vitaGL or vitaShaRK program.** Link `vcgshark vcg` in place of
`vitashark SceShaccCgExt SceShaccCg_stub`. Your source stays the same.

vcg covers most of the Cg that ports use. Of 281 shaders taken from public
Vita ports and vitaGL's samples, 279 compile and give the same results as
their source. A full game with its own shaders, Jazz² Resurrection, runs on it
with frames 1 to 3% longer than with Sony's compiler. Anything vcg doesn't know
gives a clear error with a line number. See [the language it accepts](tools/vcg/README.md#the-language).

## Features

**Drawing**
- Vertex layouts, uniforms and samplers found by name
- Blending, depth, stencil, culling, viewport and scissor
- Render to texture, and 2x or 4x MSAA
- Raw `sceGxm*` calls work alongside it at any point

**Textures and memory**
- Linear, swizzled, DXT1/3/5 and 16 or 256 color palette textures
- Mipmaps, trilinear filtering and level bias
- Small allocations share memory blocks, so thousands of small textures fit

**2D and maths**
- Sprites, sprite sheets, shapes and bitmap text, up to 10,000 quads a draw
- Vectors, matrices and quaternions, with NEON for the heavy ones

**Tools**
- `vcg`: the shader compiler, as a program and as a library
- `gxptool`: assembles and disassembles `.gxp` files, and runs shaders on
  your PC
- An optional on-screen profiler, left out of the library unless you ask

## Performance

Measured on a PS Vita, with both libraries drawing identical pictures:

| | vgx | vitaGL |
|---|---:|---:|
| CPU time for one textured cube | **2.39 µs** | about 4.7 µs |
| CPU time for one sprite with its 4 vertices | **3.58 µs** | 7.23 µs |
| Frame of 2,000 sprites, one draw each | **9.27 ms** | 14.83 ms |

vgx saves CPU time: 25% to 64% in the scenes measured. Where the GPU is the
limit it is not faster, and was 1% to 3% slower. All the numbers are in
[hardware results](docs/hardware-results.md).

## Testing

A feature counts as done when it passes on a real Vita. There have been 119
hardware runs so far, on firmware 3.65. These suites run on your PC, with no
Vita needed:

| Suite | Tests | Checks |
|---|---:|---|
| `tools/vcg` | 514 | compiling, running shaders, comparing with Sony's output |
| `tools/gxptool` | 76 | assembling, disassembling and evaluating |
| `tests/host` | 20 | drawing, batching and vgx2d on a stand-in GXM |

How to run them: [testing guide](docs/testing.md) and
[CONTRIBUTING](CONTRIBUTING.md).

## Known limits

- **vcg:** `half` is computed as `float`, but for blurs. No loops with a count known only at
  run time, no textures in vertex shaders, and one color output. Shaders that
  need the GPU's `dual` instructions don't compile yet.
- **vgx:** no PVRTC textures, and no float or tiled render targets. Scissor
  snaps to a 32 pixel grid, as GXM's own does.
- No vitaGL game has been moved to vgx itself yet.

## Documentation

| Document | What's in it |
|---|---|
| [Details](docs/details.md) | each part of the library, with examples |
| [Porting guide](docs/porting.md) | vitaGL calls and their vgx counterparts |
| [vcg](tools/vcg/README.md) | the shader language and how it compiles |
| [gxptool](tools/gxptool/README.md) | the assembler and its text format |
| [Hardware results](docs/hardware-results.md) | every run, and what each one found |
| [Changelog](CHANGELOG.md) | what changed in each version |

## License and credits

Vita GX is under the [zlib license](LICENSE), its built-in shaders included.
vgx2d's default font, Spleen, is BSD 2-Clause: include its notice if your game
uses vgx2d.

gxptool's instruction tables build on the henkaku wiki's SGX543 page (CC BY).
The project contains no Sony files, no vitaGL code and no GPL code.
[CREDITS](CREDITS.md) lists everything, with full license texts.
