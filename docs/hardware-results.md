# Hardware results

Every part of vgx was run on a real PS Vita before it was called done,
and the whole release build ran once more before release (run 24, and
again with the speed features and the splash in run 33).
Test console: PS Vita, firmware 3.65 (HENkaku), apps installed with
VitaShell. December 22 and 23, 2026. Each pack checks itself and writes
`results.txt` to `ux0:data/vgx/<TITLEID>/`; how to run them and what each
test means is in `docs/testing.md`.

## Final state of every pack

| Pack | Title ID | Final result | Run |
|---|---|---|---|
| Cube demo (with the splash) | VGXC00001 | runs at 60 fps | 1, 31, 33, 45 |
| Cube demo, red/blue swap shader | VGXC00002 | pass | 1 |
| Shader test pack (gxptool) | VGXT00001 | 18 of 18 | 9, 31, 33, 45 |
| Stage 2: buffers, textures, programs, state | VGXS00001 | 15 of 15 | 4, 16, 17, 31, 33, 36, 37, 39, 40, 44, 45, 48, 50, 57 |
| Render to texture | VGXR00001 | 14 of 14 | 5, 16, 17, 31, 33, 36 to 42, 44, 45, 48, 49, 50, 57 |
| vcg fragment shaders | VGXV00001 | 18 of 18 | 8, 16, 17, 31, 33, 45, 57 |
| vcg vertex shaders | VGXW00001 | 24 of 24 | 12, 16, 17, 31, 33, 41, 42, 45, 57 |
| Bench, vgx | VGXB00001 | all 14 scenes | 14 to 17, 31, 33, 46 |
| Bench, vitaGL (comparison only) | VGXB00002 | all 7 scenes | 15 to 17, 31 |
| 2D API (vgx2d) | VGXD00001 | 20 of 20 | 17, 31, 33, 36, 37, 39, 40, 44, 45, 48, 50, 57 |
| vcg control flow and maths | VGXF00001 | 20 of 20 | 22, 31, 33, 41, 44, 45, 57 |
| Maths (vgx_math, NEON) | VGXM00001 | 18 of 18 | 23, 31, 33, 45 |
| Speed features (batching, uniform skip) | VGXP00001 | 7 of 7 scenes | 25, 26, 31, 33, 46 |
| Speed features with the profiler | VGXP00001 | 8 of 8 scenes | 25, 26, 31, 33 |
| Start-up splash, also while loading | VGXL00001 | 9 of 9 | 27, 31, 33, 45, 50, 117 |
| Stencil | VGXN00001 | 13 of 13 | 35, 36, 40, 44, 45, 50, 57 |
| MSAA | VGXE00001 | 14 of 14 | 43, 44, 45, 48, 50, 57 |
| DXT textures | VGXU00001 | 15 of 15 | 37 to 40, 44, 45, 48 |
| Mipmaps | VGXI00001 | 17 of 17 | 39, 40, 44, 45, 48 |
| GPU memory | VGXA00001 | 6 of 6 | 40, 44, 45, 48 |
| Palette textures | VGXO00001 | 9 of 9 | 47 |
| Ports shaders (vcg) | VGXQ00001 | 47 of 47 | 53 to 55, 57 |
| vcg on the Vita | VGXY00001 | 4 of 4 | 58 to 60 |

## Numbers worth knowing

- **Draw cost (run 16):** a textured cube with its own matrix and tint
  costs 2.39 µs of CPU through vgx and about 4.7 µs through vitaGL. A
  single sprite with its 4 vertices: 3.58 µs against 7.23 µs.
- **Bench (runs 14 and 15):** both builds draw byte-for-byte identical
  pictures. Where the GPU is the limit, frame times are within about 3%.
  vgx uses 23% to 47% less CPU time in every scene that draws. With one
  draw per sprite (2,000 sprites), vgx takes 11.0 ms a frame against
  vitaGL's 14.5 ms.
- **Bench again (run 28, with the uniform skip on):** vgx uses 25% to 64%
  less CPU in every scene that draws; 2,000 sprites one draw each take
  9.27 ms a frame against 14.83 ms. Where the GPU is the limit vgx is 1 to
  3% slower. Runs 28 to 30 moved vgx's rings, per-frame memory, buffers,
  texture and depth buffer into VRAM, where vitaGL keeps them: none of it
  changed the times by more than 1%.
- **Final passes (runs 31 and 33):** all 13 apps pass from the release build, the
  bench draws the same pictures as before, and against vitaGL in the same
  session vgx is at most 1.3% slower where the GPU is the limit and 3% to
  50% faster everywhere else, with 23% to 64% less CPU.
- **vgx's own clear shaders (run 34):** with the clear pass on shaders
  built by vcg in place of vita2d's, all 13 apps pass again with the same
  counts, and every screenshot without on-screen timings is byte for
  byte the same as in run 33.
- **vgx2d (run 17):** 2,000 sprites drawn one call each cost 1.79 ms of
  CPU a frame, down from 6.85 ms with one draw per sprite. Text costs
  about 0.56 µs a glyph; a rotated sprite about 2.2 µs.
- **vgx_math (run 23):** a 4x4 matrix multiply takes 260 ns with NEON
  against 1,322 ns in C; batched vec4 transforms 54 ns a vector against
  163 ns. C and NEON results agree to about 1.5e-7.

## What the runs found

The runs were not all passes. These are the hardware facts they turned
up, each now handled in the code:

- An f32 operand outside registers i0 to i3 is a register pair with only
  `.x` and `.y`; `.z` and `.w` read 0. gxptool refuses those reads (run 1).
- A `nop nosched` is needed after `phas`; gxptool refuses the gap (runs 6
  to 8).
- Vertex shaders must not use `i3` (runs 10 to 12).
- Texture swizzle puts y in the lowest bit; `SCE_GXM_CULL_CW`/`CCW` name
  NDC winding (run 2).
- DXT textures (a probe before run 37): linear layout is refused
  (`SCE_GXM_ERROR_UNSUPPORTED`). Swizzled, the 4x4 blocks lie in the same
  order as swizzled texels, y in the lowest bit. Sizes that aren't powers
  of two need `sceGxmTextureInitSwizzledArbitrary` and lie inside the next
  powers of two.
- DXT3 and DXT5 blocks with color0 <= color1 are decoded in DXT1's
  three-color mode, though both formats always mean four colors. vgx turns
  such blocks round as it uploads them.
- vcg's `sin` and `cos` keep sin2 + cos2 = 1 and the double angle formulas
  to about 0.000006 from -6 to 7 radians, the finest the test can see (run
  41).
- Allocating and freeing a 1 MiB kernel block with its GPU mapping takes
  about 18 ms; a 256-byte part of a shared one about 8 us (run 40).
- Textures and render targets work at any 64-byte step in a block, and the
  GPU writes nothing outside a linear target or its depth and stencil
  buffers, at odd sizes too (run 40).
- Mip levels (two probes before run 39, 150 levels, 0 texels wrong) follow
  one another. Each takes half the sides of the one before, starting from
  the texture's sizes rounded up to powers of two (at least 8 texels per
  row when linear, one block for DXT). Inside that room a level is laid
  out by its own size, `width >> level`: linear rows padded to 8 texels,
  swizzled ones inside the next powers of two.
- `SCE_GXM_TEXTURE_MIP_FILTER_ENABLED` blends the two nearest levels;
  without it the GPU takes the nearest. The min filter only sets how each
  level is sampled: `MIPMAP_LINEAR` acts as `LINEAR` and `MIPMAP_POINT` as
  `POINT`. The LOD bias counts eighths of a level from 31.
- The GPU works out the level from sides rounded to the nearest power of
  two (96 counts as 128, 92 as 64), and its log2 is a straight line between
  whole levels: half way to the next level blends 41%, not 50%.
- Linear filtering at a size that isn't a power of two is up to 6/255 off
  the exact weights (30x18, random texels), for RGBA8 and DXT alike (runs
  37 and 38).
- MSAA samples sit on rotated grids: at 2X a quarter and three quarters
  into the pixel, at 4X an eighth, three, five and seven eighths, both
  across and down. The GPU averages them when it writes the tile (run 43).
- GXM makes render targets up to 4096 pixels wide at 2X and 4X too (64
  high; made, not drawn on, run 43).
- 4-bit palette texels: the first of a byte's two is its low 4 bits, in
  linear rows and in swizzled order alike, where the second is the texel
  below. The GPU looks colors up before it filters (run 47).
- A render target made for one scene per frame can take 12. Making it for 8
  gained about 2 ms on 25 scenes, for up to 0.8 MB more memory per target
  (run 49 and a variant of it).
- Points only show in GXM's point polygon mode (run 51), and take their
  size from the vertex shader's `PSIZE`, or from leftovers without one
  (run 52).
- The state of textures read in the code goes into the constant block, 4
  words each. The table for it counts texture unit * 4 + word (run 55).
- Conditions, predicated moves and `r` registers work in vertex shaders as
  in fragment shaders (run 53).
- In two-sided mode GXM's front faces are the clockwise ones in NDC, the
  opposite of vgx's and GL's, so vgx hands it the two swapped (run 35).
- GXM's scissor (region clip) snaps outward to a 32 px grid (run 3).
- `sceGxmTextureSetMagFilter` returns success but leaves the mag filter
  bits alone, so vgx writes them itself (runs 3 and 4).
- A fragment shader that uses `discard` needs the control word
  `0x0000e000` in constant slot 0 (slot 4 also works; 2, 6 and 8 do not)
  (runs 18 to 22).
- A wrong phase table can crash the GPU and power the Vita off; gxptool
  now refuses bad phase tables (run 21).
- The Vita can auto-sleep in the middle of a long run, so the test apps
  keep it awake (run 16).
- With the screen off, the Vita's Wi-Fi slows to a few KB/s, and one
  screenshot write timed out the bench's own watchdog (run 24, first
  try). Turning the screen on before downloading results fixes the
  transfers; the retry passed.

## Run list

| Run | What ran | Result |
|---|---|---|
| 1 | cube, cube swap, shader test pack | cube pass, swap pass, shaders 14 of 16 |
| 2 | stage 2 | 10 of 15 (swizzle and cull fixed) |
| 3 | stage 2 | 14 of 15 (mag filter fixed) |
| 4 | stage 2 | 15 of 15 |
| 5 | render to texture | 11 of 11 |
| 6 | vcg fragment pack | 16 of 16 |
| 7 | vcg fragment pack, 6 repeats | 17 of 17 each time |
| 8 | vcg fragment pack with a replay of run 6 | 18 of 18, scheduling cause confirmed |
| 9 | shader test pack | 18 of 18 |
| 10 | vcg vertex pack | 21 of 23 |
| 11 | vcg vertex pack | 22 of 23 |
| 12 | vcg vertex pack | 23 of 23 |
| 13 | bench, both builds | vgx 5 scenes then a stop; vitaGL start-up crash |
| 14 | bench, both builds | vgx all scenes; vitaGL shader loading fixed for run 15 |
| 15 | bench, vitaGL build | all scenes |
| 16 | draw state cache, six apps | all pass, cube draw 2.39 µs |
| 17 | vgx2d plus regression packs | 2D 20 of 20, every other pack unchanged |
| 18 | vcg control flow pack | 12 of 17 (discard) |
| 19 | vcg control flow pack | 12 of 18 |
| 20 | vcg control flow pack | 12 of 18 |
| 21 | vcg control flow pack with probes | 16 of 18, discard fixed |
| 22 | vcg control flow pack | 18 of 18 |
| 23 | maths pack | 18 of 18 |
| 24 | release pass: all ten release apps from vgx-0.1.0 | every app passes, pictures identical to earlier runs; the bench passed on its one retry |
| 35 | stencil pack | 11 of 13 (front and back faces swapped) |
| 36 | stencil pack, render to texture, stage 2, 2D | all pass: 13 of 13, 11 of 11, 15 of 15, 20 of 20 |
| 37 | DXT pack, render to texture, stage 2, 2D | DXT 14 of 15 (filter precision at 30x18); the others pass in full |
| 38 | DXT pack with an RGBA8 control, render to texture | 15 of 15, 11 of 11 |
| 39 | mipmap pack, DXT, render to texture, stage 2, 2D | all pass: 17 of 17, 15 of 15, 11 of 11, 15 of 15, 20 of 20 |
| 40 | memory pack, mipmaps, DXT, stencil, render to texture, stage 2, 2D | all pass: 6 of 6, 17 of 17, 15 of 15, 13 of 13, 11 of 11, 15 of 15, 20 of 20 |
| 41 | vcg control flow and vertex packs with `sin`, `cos`, `tan`; render to texture | all pass: 20 of 20, 24 of 24, 11 of 11 |
| 42 | vcg vertex pack, smaller tiles; render to texture | 24 of 24, 11 of 11 |
| 43 | MSAA pack | 14 of 14 |
| 44 | MSAA, memory, mipmap, DXT, stencil, vcg control flow, render to texture, stage 2 and 2D packs; the splash with the screen at 4X | all pass: 14 of 14, 6 of 6, 17 of 17, 15 of 15, 13 of 13, 20 of 20, 11 of 11, 15 of 15, 20 of 20 |
| 45 | the 0.2.0 build, with the splash only shown when asked for: the cube, the splash and every test pack | all pass, every test |
| 46 | the 0.2.0 build: speed scenes, bench (vgx) | 7 of 7, all 14 scenes |
| 47 | palette texture pack | 9 of 9 |
| 48 | memory, mipmap, DXT, MSAA, render to texture, stage 2 and 2D packs | all pass: 6 of 6, 17 of 17, 15 of 15, 14 of 14, 11 of 11, 15 of 15, 20 of 20 |
| 49 | render to texture, with several scenes per target | 14 of 14 |
| 50 | render to texture, MSAA, splash, stencil, stage 2 and 2D packs | all pass: 14 of 14, 14 of 14, 5 of 5, 13 of 13, 15 of 15, 20 of 20 |
| 51 to 53 | ports shaders pack | 18 of 45 and 38 of 45 (points, and the pack's own answers), then 45 of 45 |
| 54 | ports shaders pack; 191 shaders of public ports | 45 of 45, 191 of 191 |
| 55 | ports shaders pack with textures read at computed coordinates in units 1 to 3 | 47 of 47 |
| 56 | 200 shaders of public ports and vitaGL's samples | 200 of 200 |
| 57 | ports shaders, vcg fragment, vertex and control flow, stencil, MSAA, render to texture, stage 2 (now with lines) and 2D packs | all pass, every test |
| 58 | vcg compiling on the Vita | 4 of 4; 66 shaders the same bytes as on the PC |
| 59 | the same with 281 shaders of public ports | 229 compile, as on the PC, all the same bytes |
| 60 | the same after making vcg faster, with 90 of those | 4 of 4, the same bytes; the slowest 0.9 s, not 8.2 s |
| 61 to 63 | vitaGL, 23 pictures: with Sony's compiler, then with vcg | 23 of 23 with Sony's; two gaps in vcg (`discard`) |
| 64 | vitaGL on vcg; ports shaders pack with the new features | 23 of 23, the same pictures; 57 of 57 |
| 65 | vitaGL on vcg, ports shaders, vcg on the Vita | 23 of 23, 57 of 57, 4 of 4 |
| 66 | 16 small shaders through Sony's compiler, to see how it takes derivatives and loads from memory | nothing drawn |
| 67 to 69 | vitaGL with eight lights and `dFdx`, ports shaders | derivatives 0; two clip planes wrong now and then; memory loads right |
| 70 | ports shaders | 55 pass, then `v_many` crashed the GPU: vertex loads without `skipinv` |
| 71, 72 | ports shaders, vcg control flow, vcg on the Vita; vitaGL many times | 62 of 62, 20 of 20, 4 of 4; the clip planes' cause found (`clip_en`) |
| 73 | vitaGL on vcg twice and on Sony's compiler; ports shaders, vcg control flow and vertex packs, vcg on the Vita | 34 of 34 each time; 62 of 62, 20 of 20, 24 of 24, 4 of 4 |
| 74 | 13 small shaders through Sony's compiler: arrays indexed by a value, mip levels, cube maps, arrays of structs | nothing drawn |
| 75 to 77 | vitaGL with mip levels, a cube map and an indexed array, on vcg and on Sony's compiler | the same pictures with both; the test's own expectations put right |
| 78 | vitaGL on vcg twice and on Sony's compiler; ports shaders, vcg control flow and vertex packs, vcg on the Vita | 37 of 37 each time; 65 of 65, 20 of 20, 24 of 24, 4 of 4 |
| 79 | the 0.3.0 build: every test app, vitaGL on vcg, the speed scenes and the bench (vgx) | all pass; a draw call cost 8% more than in 0.2.0 |
| 80 | the same after moving what remembers the polygon mode out of the way of the busy draw state | all pass; a draw call costs what it did in 0.2.0 |
| 81 | a full game: Nanosaur (vitaGL's fixed functions, played by a script with a fixed clock) on vcg and on Sony's compiler, 18 pictures of each; what min and max make of something that is not a number; the packs with vcg shaders | lit surfaces too dark on vcg, from the order of clamp's two steps; fixed, and all 18 pictures the same to 1 of 255. 14 shaders compiled in 0.3 s, against 3.7 s. min and max give the operand that is a number. 69 of 69, 18 of 18, 20 of 20, 24 of 24, 4 of 4, 37 of 37 |
| 82 | the 0.3.1 build: every test app, vitaGL on vcg, the speed scenes and the bench (vgx) | all pass |
| 83 | arrays of structs: 13 layouts through Sony's compiler; ports shaders; a batch of 585 instances (60,840 bytes) indexed up to its end | the same names and places as Sony's; 72 of 72; right |
| 84 | 16 shaders that did not fit before: Jazz2's scalers (up to 3,386 instructions), vitaGL's ambient occlusion, Max Payne's; ports shaders, vcg on the Vita, vitaGL on vcg; compile times | 16 of 16; 74 of 74, 4 of 4, 37 of 37; 0.5 to 7.5 s, Sony's compiler 16.4 and 17.7 s for the two that take vcg 0.9 s |
| 85 | the showcase: shadows with a mirrored floor, 960 cubes, 2D, glow; its time per pass | right; 40, 30, 60 and 30 frames a second at 333 MHz CPU and 222 MHz GPU. A 150-instruction shader for every lit pixel was the cost at first (18 frames a second); 56, with the rest worked out per corner, made up most of the difference |
| 86 | a full game with its own 71 shaders, Jazz2 (played by a script with a fixed clock, three levels), on vcg and on Sony's compiler, before and after the compact pixel shaders; every app with vcg shaders | same pictures but for smoke and sparks, which move at random. Frames a second in the three levels: 23, 19, 23 before, 33, 30, 32 after, 35, 31, 35 with Sony's. Compiling all 71: 2.9 s, Sony's 35.7 s. A shader that doesn't fit is given up after 3.1 s, 17.1 before. ports shaders 74 of 74, vitaGL on vcg 37 of 37, the others all pass; the showcase 60, 40, 60 and 34. Not solved: the 3xBRZ filter, off in the game's Vita version, crashed the GPU at full screen |
| 87 | vcg with maths once per draw and registers used again: every app with vcg shaders; Jazz2 again, twice on vcg and once on Sony's compiler | all pass (ports shaders 74 of 74, vitaGL on vcg 37 of 37); pictures the same as run 86's where nothing is random. No speeds: the same build took 21.7 ms a frame in one run and 29.9 in the next, so the Vita's clocks change between runs. That puts run 86's comparison with Sony's compiler in doubt too; its frame times are from one run each |
| 88 | vgx with 16 texture units, and draws refused when a texture is missing: vcgflow with a new test, render to texture, stage 2, 2D, splash | 21 of 21, 14 of 14, 15 of 15, 20 of 20, all pass. Before, a shader reading a fifth texture crashed the whole Vita, twice |
| 89 | Jazz2 in the order vcg, Sony, Sony, vcg, with the clocks set and logged (333 MHz CPU, 222 GPU, 111 crossbar throughout); each of 38 of its pixel shaders on its own, full screen | milliseconds a frame in the three levels: vcg 29.6, 31.6, 29.5 and 29.7, 31.3, 29.3; Sony's 25.2, 28.5, 25.3 and 25.2, 28.3, 25.3. The 38 shaders together: vcg 1.25 times Sony's time, 6 of them faster than Sony's, the slowest 2.7 times. The one that draws most of the game takes the same time in both with water in the level; without it Sony's jumps over a third of the code, which vcg did not do yet |
| 90 | vcg with jumps over what a draw doesn't need: every app with vcg shaders (ports shaders with the new jump test), then Jazz2 twice | all pass, ports shaders 76 of 76. Milliseconds a frame: 20.3, 22.1, 20.1 in the run after the test apps, 27.6, 29.9, 27.4 in the run after that. Run 87 had the same jump in speed, also right after the test apps and with the same clocks reported; the cause is not known. The second run compares with run 89: 5% to 9% more than Sony's |
| 91 | vcg with four comparisons at once and unused lanes left out: ports shaders, vcgflow, vitaGL on vcg, 2D, showcase; Jazz2 before and after the showcase; 38 of its pixel shaders on their own | all pass, ports shaders 78 of 78. Jazz2 27.4, 29.5, 27.1 and 27.4, 29.7, 27.1 ms a frame: 9%, 4% and 7% more than Sony's in run 89. The 38 shaders together 1.13 times Sony's time (1.25 in run 89); one shader alone varies by up to a third from run to run, Sony's too. The showcase is not what made Jazz2 fast in runs 87 and 90 |
| 92 | blurs at half precision: every app with vcg shaders, 2D, splash, showcase, then Jazz2 | all pass, ports shaders 79 of 79; Jazz2's pictures within 1 of 255 of run 87's where nothing is random. 20.0, 21.9, 19.7 ms a frame, fast as in runs 87 and 90 and so not to be compared with Sony's in run 89. All three came right after the full set of nine apps; run 91, without vcgtest, vcgvert, vcglib and the splash, was not fast |
| 93 | Jazz2 with vsync off, so that no frame waits for the screen; what makes some of its runs fast; how fast the GPU reads textures from each kind of memory | vcg 26.9, 29.5, 26.7 ms a frame, Sony's compiler 25.2, 28.1, 25.3: 5% to 7% more (two and three runs). Four more vcg runs came out within 1% of that. One vcg run stopped in the second level, with no crash dump; seven others with vsync off did not, and the cause is not known. Right after the splash app the same build took 19.9, 21.8, 19.5: every frame about a quarter shorter, with the same clocks reported. It happened after the splash and vcgvert, not after vcglib and vcgtest, and not every time; the cause is not known. Reads all over a 4 MB texture took about 3 times as long from main memory as from video memory; Jazz2 took the same time with its textures in either |
| 94 | a first 0.4.0 build: every test app, vitaGL on vcg, the speed scenes and the bench (vgx) | all pass, but a textured draw call cost 7% more than in 0.3.1: 16 texture units had pushed the state every draw reads apart. In the order of use it costs what it did (2.62 microseconds for a sprite, 2.74 for a cube) |
| 95 | the 0.4.0 build: every test app, vitaGL on vcg, the speed scenes; the bench (vgx) before it on the same build | all pass; draw calls as fast as in 0.3.1 |
| 96 | vcg with jumps on conditions that differ from pixel to pixel: every app with vcg shaders, Jazz2 with vsync off, and four of its shaders that jump, on their own, twice | all pass, ports shaders 80 of 80. Jazz2 27.0, 29.6, 26.7 ms a frame, as before. The four shaders took 2% to 7% longer with the jump over 28 to 61 instructions, as the jump cost each 2 to 9 more |
| 97 | when a jump per pixel pays: shaders with 45, 93 and 181 instructions to skip for 10%, 25%, 50% and 90% of the pixels, each with the jump and without, twice | faster with it in every case: 3% to 33% when 10% skip, 3 to 8 times as fast when 90% do. The jump cost 4 to 5 instructions here |
| 98 | vcg with the shorter atan2 and constants read in place: every app with vcg shaders, Jazz2, 37 of its pixel shaders on their own, twice | all pass, ports shaders 80 of 80. Jazz2 27.2, 29.1, 26.7 ms a frame. The 37 shaders together 1.12 times Sony's time, 11 of them faster than Sony's |
| 99 | vcg with floor in one instruction: as run 98, with all 38 shaders | all pass, ports shaders 81 of 81. Jazz2 26.7, 29.0, 26.5 ms a frame; the 38 shaders 1.10 times Sony's time |
| 100 | and with two constants in a pair of registers: the same | all pass, 81 of 81. Jazz2 26.7, 29.0, 26.3 ms a frame, 3% to 6% more than Sony's in run 93; the 38 shaders 1.09 times Sony's time |
| 101 | a texture read, and ddx and ddy, after a jump that only some pixels take, against the same shader without jumps, on a texture whose mip levels have colors of their own | wrong for about 7,000 and 5,000 pixels of the screen, by up to 14 of 255: neighbors that jumped have other values in their registers. vcg no longer jumps per pixel before either. No release had it |
| 102 | the same without those jumps, and texture reads after a jump on a uniform; every app with vcg shaders. In between: the jump kept, with `syncstart` on the instruction before the read, as Sony's compiler has it | every picture the same to the pixel; all apps pass, ports shaders 82 of 82. The `syncstart` crashed the GPU. Sony's shaders that use it have bit 1 of `program_flags` set, which that one did not |
| 103 | the shader of run 101 with its jump, unchanged but for bit 1 of `program_flags`, which Sony's compiler sets in all 8 shaders we have where pixels take different ways, and in none of the others | crashed the GPU; without the bit the same code ran in run 101. It needs `syncstart` too: run 104 |
| 104 | jumps that only some pixels take, against the same shaders without jumps, to the pixel: with and without bit 1 of `program_flags`, and with the bit and `syncstart` on the instruction before every texture read, ddx and ddy (35 shaders, 22 of them random). Then what the bit costs, and every app with vcg shaders | without the bit wrong wherever neighbors go different ways, even with no texture read after the jump: about 8,200 pixels a frame around circles, half the screen for columns one pixel wide. (`main` had this for a day, no release did.) With the bit, and `syncstart` where something compares neighbors, every picture is the same to the pixel. Sony's compiler has both in all 8 shaders we have; one without the other is what crashed runs 102 and 103. The bit makes a whole program 15% to 35% slower, with a jump or without, so a jump over 93 instructions of about 100 pays from one pixel in four. All apps pass, ports shaders 82 of 82. One crash in between was the test's own: it read a program of 8.5 KB into 8 KB |
| 105 | vcg with shorter pixel shaders (no `nop` after a texture read, the last operation writing the color, vectors put together in place, dot products, offsets in one instruction): every app with vcg shaders, and Jazz2's 38 pixel shaders on their own | all pass, ports shaders 85 of 85. The 38 shaders together 1.03 times Sony's time, from 1.08; palette lookups 0.98 to 1.00 times, from 1.17 to 1.32 |
| 106 | Jazz2 with vsync off, vcg once and Sony's compiler twice, with the frames of a level counted from its own first one. Before, the count began while the level before it still ran and the shaders compiled, which takes Sony's compiler longer: in runs 93 to 100 the two were at other places in the second level, and a little in the third, so only their first levels compare | the same scenes now, to the pixel but for particles and animations. vcg 29.6, 33.1, 28.9 ms a frame, Sony's compiler 28.7, 32.7, 28.7 (its two runs within 0.4% of each other): 3%, 1% and 1% more. The GPU clock read 111 MHz in all three runs, 222 in the runs before, so the times themselves don't compare with those |
| 107 | vcg with shorter blends, slopes, coordinates and offsets: Jazz2's 38 pixel shaders on their own, the best of five runs, twice; Jazz2 with vsync off, twice with each compiler | the 38 shaders 1.01 and 1.02 times Sony's time; single runs of one shader differ by up to a half, so five are needed. Shield effects are the furthest behind. Jazz2 runs in one of three states, told apart by its menu: the GPU at 111 MHz all the time (8.2 ms a frame); at 222 MHz all the time (6.0); or reading 222 MHz but slower from some point in the menu on (6.0, then about 10). Only runs in the same state compare. At 111 MHz: vcg 29.7, 32.8, 29.0 ms a frame, Sony's compiler in run 106 28.7, 32.7, 28.7. In the third state Sony's took 25.3, 28.3, 25.4. One vcg run was in the second: 19.2, 20.7, 18.9. The "fast" runs 87, 90, 92 and 93 were too. What makes the third state is not known |
| 108 | the 0.5.0 build: every test app, vitaGL on vcg, the speed scenes, the showcase | all pass |
| 109 | why Jazz2 ran at different speeds: a small app that sets every clock and reads them back; Jazz2 with its clocks logged for every frame; then Jazz2 with vsync off, twice with each compiler | a plugin on the test Vita, VSH Menu 3.40, replaced the clocks each app asked for with 333 MHz CPU, 111 GPU, 111 crossbar, and did it again while the app ran; the calls returned 0. Called around it, or with the plugin off, the clocks are as set and stay so. Jazz2's first level: 29.5 ms a frame with it, 18.5 without, 17.3 with the CPU at 444. The runs above with changing speeds had the plugin on. At 333, 222 and 166 MHz throughout: vcg 18.6, 20.0, 18.3 ms a frame, Sony's compiler 18.2, 20.0, 18.1: 2%, 0% and 1% more |
| 110 | Jazz2's first level four times, with VSH Menu off and PSVshellPlus 1.4 in place of PSVshell | three runs 18.8, 18.7, 18.5 ms a frame. The first one 25.0 with the same clocks: its menu's frames took 5.6 and 10.5 ms in turn, a pair as long as one refresh of the screen, so something outside the game used the GPU for about 5 ms each refresh. That is likely the third state of run 107 as well. What draws there is not known; it came with and without the charger, and with the old plugins too |
| 111 | the profiler with clocks, a low-clock warning, the GPU shared with something else, and the wait in the display queue counted: the speed scenes with the profiler, the 2D pack, the splash | 9 of 9 scenes (one new), 20 of 20, pass. With the GPU set from 222 to 111 MHz the overlay warns, and the same frames' GPU wait goes from 1.6 to 9.5 ms; before the fix it read 0.0 at both. The sharing check has only met the real thing in recorded frame times (run 110's slow run: 4.3 ms; its fast ones: none), not live |
| 112 | a Jazz2 shield shader by vcg (35 ns a pixel, Sony's 29), and the same edited by hand to jump over its body where nothing shows | the edited one ran three times, then crashed the GPU in two runs in a row. Its first way through ended in `br +2` with one instruction left, so it landed behind the end of the program. None of the jumps in the shaders we have from Sony's compiler or vcg does that; `gxptool asm` now refuses it. Likely the cause, not proven: corrected, it ran three times without a crash, as the bad one had at first. Skipping doesn't pay here: 58.7 ns a pixel, against 41.5 without it and Sony's 39.2 in the same runs |
| 113 | vcg with a formula of its own for `acos` and `asin`, and `dot` with an axis for nothing: two Jazz2 shield shaders, the best of five runs; the apps with vcg shaders, one test new | 39.9 to 31.9 ns a pixel (Sony's 39.4), and 44.3 to 38.9 (Sony's 30.3); one shader's runs differ by up to a third. (Too uneven to compare with Sony's: run 114, with steady runs, has 35.3 to 31.1 and 37.4 to 34.2, Sony's 29.1 and 29.7.) All pass: vcgflow 22 of 22, vcgvert 24, vcgtest 18, ports 87, vcglib 4, shadertest 18, mathtest 18, rtt 14, vcgshark 37. rtt did not report its end the first time, and did the second. Before that vcgflow stopped in its new test 25, which lay below the screen and was checked outside the picture's memory: the app's own fault, now refused by the build |
| 114 | vcg with shorter `smoothstep` edges, divisions by a length, no moves into unread lanes, and `acos(1)` exactly 0: six Jazz2 shaders before and after, the best of four runs; two of them from before run 113 too, the best of three; the apps with vcg shaders | repeats within 4%. Before, after, Sony's, in ns a pixel: 35.5, 33.6, 36.5; 22.0, 20.8, 21.6; 99.2, 95.0, 104.8; 57.2, 55.9, 55.0; shields 31.1, 29.3, 29.0 and 34.2, 30.0, 29.4. All six together 279, 265, 276. The shields from before run 113: 35.3 to 29.4, and 37.4 to 30.1. Same apps as run 113, all pass |
| 115 | Jazz2 with vsync off at 333, 222 and 166 MHz, once each: vcg before runs 113 and 114, vcg now, Sony's compiler | 18.7, 20.0, 18.3 ms a frame before; 18.8, 19.9, 18.2 now; Sony's 18.2, 20.1, 18.2. No change that one run can show, likely because the shortened shaders draw little in these scenes (not measured). The new vcg takes 3% more, 1% less and the same as Sony's |
| 116 | the 0.5.1 build: every test app (21), the ports pack with the new shader forms | all pass, ports shaders 91 of 91 |
| 117 | the splash with a load behind it (`vgxSplashLoad`): sums, file reads and 64 textures of 256x256, without a splash and with it; a quick load that fails; the splash as before; the cube demo | all pass. The load took 2.50 s without the splash and 3.04 with it, set-up and fade included; 175 frames, the slowest 16.8 ms; all textures right. The failed load's result came back. By hand: the PS button in the middle of a load of 10 seconds, and back into the app, looked right |
| 118 | the starter (`examples/starter`), copied out of the repository and built on its own, with the logo while loading off and on | runs at 60 fps and quits cleanly both ways. It is loaded after 0.3 s without the logo and 1.9 s with it: the logo's least time, for a load this short |
| 119 | the 0.6.0 build: every test app (21), the bench and the starter; then the splash five more times | all pass in the end, ports shaders 91 of 91. Two did not at first. The splash with a load behind it had frames of 33 ms, 25 on average, against a limit of 20; the splash without one was slower in that run too (19.9 ms, else 17.4), so something else likely used the GPU, as in run 110. The next five runs kept 60 fps; the load took 0.5 to 0.8 s longer than without the splash. mathtest passed its 18 tests, then its log ends within the benchmarks, with no crash dump; why is not known, and the next run finished |
