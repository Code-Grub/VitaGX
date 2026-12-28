# Porting from vitaGL to vgx

This guide is for Vita homebrew that draws with vitaGL and wants to move
to vgx. It maps the GL calls a typical vitaGL app makes onto vgx calls and
lists the differences that need real changes.

vgx is not a GL implementation. It is a thin C API on GXM, closer to
Citro3D than to OpenGL: you give it compiled shaders, GPU memory and
explicit state, and it gives you the GXM speed with less code than raw
GXM. A port therefore rewrites the renderer's GL calls; the rest of the
game stays as it is.

Status: the mapping below is the one `examples/bench` uses. It does the
same work through both libraries (`backend_vgl.c` and `backend_vgx.c`),
and both builds draw the same pictures on hardware. No published vitaGL
game has been ported yet; if you port one, an issue or pull request with
what you ran into is very welcome.

## Before you start

- **One graphics library per app.** vgx and vitaGL each set up GXM
  themselves, so an app uses one or the other, not both.
- **GLSL shaders need rewriting in Cg.** vgx loads precompiled `.gxp`
  shaders. Write them in Cg and compile them on your PC with `vcg` (see
  the README for the subset it supports). If your app already has Cg
  shaders, they may compile as they are, as long as they stay within
  vcg's subset; anything outside it is a clear compile error. An attribute
  in a struct is found under its full name, such as `input.aPosition`. A port that
  makes its shaders while it runs can compile them there with `libvcg`.
  Neither way needs `libshacccg.suprx`. To keep vitaGL and only replace the
  shader compiler, see "Keeping vitaGL" below.
- **No fixed-function GL.** `glBegin`/`glEnd`, the matrix stack, `glColor`,
  lighting and texture environments have no counterpart. Draw with
  shaders, and use `vgx_math.h` (or your own maths) for matrices. For 2D
  (sprites, rectangles, lines, text), `vgx2d.h` does the batching for you.
- **Vertex and index data must be in GPU memory.** vitaGL copies
  client-side arrays for you; vgx draws straight from GPU-mapped memory.
  Write per-frame vertices into `vgxFrameAlloc` memory instead of a
  `malloc`ed array, and keep static meshes in a `vgxBuffer`.

## Set-up and the frame

| vitaGL | vgx |
|---|---|
| `vglInit(...)`, `vglInitExtended(...)` | `vgxInit(NULL)`, or `vgxInitParamsDefault(&p)`, change fields, `vgxInit(&p)` |
| `vglSetDisplayBufferCount(2)` | always 2 display buffers |
| `vglWaitVblankStart(GL_FALSE)` | `vgxSetVsync(0)` (or `p.vsync = 0`) |
| `glClearColor(r, g, b, a)`, `glClearDepthf(d)` | `vgxRenderTargetSetClear(vgxGetScreen(), VGX_CLEAR_ALL, 0xRRGGBBAA, d)`, set once |
| `glClear(...)` at the start of a frame | `vgxFrameBegin(); vgxFrameDrawOn(vgxGetScreen());` (clears to the set colour and depth) |
| `vglSwapBuffers(GL_FALSE)` | `vgxFrameEnd()` |
| `glFinish()` | `vgxFinish()` |
| `glGetError()` | each vgx call that can fail returns a negative error |
| shutdown | `vgxFini()` |

A frame looks like this:

```c
vgxFrameBegin();
vgxFrameDrawOn(vgxGetScreen());
/* ... draws ... */
vgxFrameEnd();
```

Clearing happens when a target's scene starts, not with a separate call
in the middle of a frame.

## Keeping vitaGL

A port that stays on vitaGL can still drop Sony's shader compiler. In its
link line, put

```
vitaGL vcgshark vcg
```

where it has `vitaGL vitashark SceShaccCgExt SceShaccCg_stub`. Nothing in the
code changes, `vitashark.h` can stay, and players don't need
`libshacccg.suprx`. Things to know:

- vcg knows a part of Cg. A shader outside it fails to compile, and the log
  callback (`shark_install_log_cb`) says why and where. Try your shaders on
  a PC first: `vcg shader.cg --eval`.
- Missing for vitaGL's fixed functions: `GL_FIXED` vertex data. Missing for
  GLSL: uniform blocks, textures in vertex shaders, more than one color
  output. Arrays of structs work in Cg; through vitaGL they are untried.
- vitaGL keeps compiled shaders in `ux0:data/shader_cache`, and those of its
  fixed functions are shared by every app with the same vitaGL. An app may
  find some there that Sony's compiler made, and leaves its own for others.
  When you compare compilers, look that you aren't testing the cache.

## Shaders and programs

| vitaGL | vgx |
|---|---|
| `glCreateShader`, `glShaderSource`/`glShaderBinary`, `glCompileShader` | compile offline: `vcg shader_v.cg -o shader_v.gxp`, embed the `.gxp`; or on the Vita, `vcgCompile(source, NULL, &gxp, NULL, log, sizeof(log))` from `libvcg.h` |
| `glCreateProgram`, `glAttachShader`, `glBindAttribLocation`, `glLinkProgram` | `vgxProgramInit(&prog, vertexGxp, fragmentGxp, &layout)` |
| `glUseProgram(p)` | `vgxBindProgram(&prog)` |
| `glGetUniformLocation(p, "uMvp")` | `vgxProgramGetUniform(&prog, VGX_STAGE_VERTEX, "uMvp", &u)` |
| `glUniformMatrix4fv(loc, 1, GL_FALSE, m)` | `vgxProgramSetUniformF(&prog, u, 0, 16, m)` |
| `glUniform4fv(loc, 1, v)` | `vgxProgramSetUniformF(&prog, u, 0, 4, v)` |
| sampler uniform + `glUniform1i(loc, unit)` | `unit = vgxProgramGetSampler(&prog, "uTex")` |

Points to know:

- **The vertex layout is part of the program.** GXM bakes the attribute
  layout into the vertex program, so you describe it once, by attribute
  name, when you create the program. The same shaders with two different
  vertex formats are two `vgxProgram`s.

  ```c
  vgxVertexLayout l;
  vgxVertexLayoutInit(&l);
  vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(Vertex, x));
  vgxVertexLayoutAdd(&l, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(Vertex, u));
  vgxVertexLayoutAdd(&l, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, offsetof(Vertex, color));
  vgxVertexLayoutSetStride(&l, 0, sizeof(Vertex));
  ```

  This replaces `glVertexAttribPointer` and `glEnableVertexAttribArray`.
- **Uniforms belong to the program and keep their values,** as in GL.
  They upload with the next draw that uses them; a draw with the same
  program as the draw before and no new values uploads nothing.
- **Matrices:** keep them column-major, as GL uses them. A GLSL
  `uMvp * aPosition` becomes `mul(aPosition, uMvp)` in Cg, and the matrix
  uploads unchanged. `vgx_math.h` uses the same layout (`vgxMat4Perspective`,
  `vgxMat4LookAt`, `vgxMat4Mul` and so on).

## Buffers, textures and draws

| vitaGL | vgx |
|---|---|
| `glGenBuffers` + `glBufferData(..., GL_STATIC_DRAW)` | `vgxBufferInit(&buf, VGX_MEM_RAM, size, data)` |
| client-side arrays or `GL_STREAM_DRAW` data each frame | `v = vgxFrameAlloc(size, 16)`, write the vertices into `v` |
| `glBindBuffer(GL_ARRAY_BUFFER, b)` + attribute pointers | `vgxBindVertexBuffer(0, buf.data)` (or the `vgxFrameAlloc` pointer) |
| `glDrawArrays(mode, first, count)` | `vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, first, count)` |
| `glDrawElements(mode, n, GL_UNSIGNED_SHORT, idx)` | `vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idxBuf.data, n)` |
| `glGenTextures` + `glTexImage2D(..., GL_RGBA, GL_UNSIGNED_BYTE, px)` | `vgxTextureInit(&tex, w, h, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_SWIZZLED, VGX_MEM_VRAM)` + `vgxTextureUpload(&tex, px, 0)` |
| `glCompressedTexImage2D(..., GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, ..., blocks)` | `vgxTextureInit(&tex, w, h, SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR, VGX_TEX_SWIZZLED, VGX_MEM_VRAM)` + `vgxTextureUpload(&tex, blocks, 0)`; DXT3 is `UBC2_ABGR`, DXT1 `UBC1_ABGR` (`UBC1_1BGR` for the RGB one) |
| `glCompressedTexImage2D(..., GL_PALETTE8_RGBA8_OES, ...)` | `vgxTextureInit(..., SCE_GXM_TEXTURE_FORMAT_P8_ABGR, ...)`, `vgxTextureUploadPalette(&tex, 0, colors, 256)` + `vgxTextureUpload(&tex, texels, 0)`; for 16 colors `P4_ABGR`, with the two texels of each byte swapped (see `vgx.h`) |
| `glTexImage2D` / `glCompressedTexImage2D` for levels 1 and up | `vgxTextureInitMips(..., 0)` in place of `vgxTextureInit`, then `vgxTextureUploadLevel(&tex, level, px, 0)` for each |
| `glGenerateMipmap(GL_TEXTURE_2D)` | `vgxTextureInitMips(..., 0)`, upload level 0, then `vgxTextureGenerateMips(&tex)`; not for DXT |
| `GL_LINEAR_MIPMAP_LINEAR`, `GL_LINEAR_MIPMAP_NEAREST` | min filter `SCE_GXM_TEXTURE_FILTER_LINEAR` with `vgxTextureSetLod(&tex, SCE_GXM_TEXTURE_MIP_FILTER_ENABLED, 0)`, or `_DISABLED` for the nearest level |
| `GL_TEXTURE_LOD_BIAS` | the last argument of `vgxTextureSetLod` |
| `glTexParameteri` filter | `vgxTextureSetFilter(&tex, mag, min)` |
| `glTexParameteri` wrap | `vgxTextureSetWrap(&tex, u, v)` |
| `glActiveTexture` + `glBindTexture` | `vgxBindTexture(unit, &tex)` |

Points to know:

- **Primitives** are GXM's: triangles, triangle strips and fans, lines
  and points. A vertex shader for points must write `PSIZE`, in pixels;
  without it the points come out in random sizes. There are no `GL_QUADS`; draw quads as two triangles with
  an index buffer.
- **Index data** is GPU memory too: a `vgxBuffer` or `vgxFrameAlloc`.
- **Texture formats:** `U8U8U8U8_ABGR` is bytes R G B A, the same order as
  `GL_RGBA` + `GL_UNSIGNED_BYTE`. `VGX_TEX_SWIZZLED` is faster for the GPU
  but needs power-of-two sizes; `VGX_TEX_LINEAR` takes any size.
- **Changing data the GPU may still read:** GL takes care of this for
  you; vgx does not. Data that changes every frame goes in `vgxFrameAlloc` memory, which
  is safe by design. To rewrite a texture or buffer in place, call
  `vgxFinish()` first, or keep two copies and alternate.
- **No mapping calls:** `vgxTexture.data` and `vgxBuffer.data` point at
  the GPU memory itself, so there is no `glMapBuffer` step.

## Render state

| vitaGL | vgx |
|---|---|
| `glEnable(GL_BLEND)` + `glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)` | `vgxSetBlendMode(VGX_BLEND_ALPHA)` |
| `glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA)` | `VGX_BLEND_PREMULTIPLIED` |
| `glBlendFunc(GL_ONE, GL_ONE)` | `VGX_BLEND_ADD` |
| `glBlendFunc(GL_DST_COLOR, GL_ZERO)` | `VGX_BLEND_MULTIPLY` |
| any other blend, `glColorMask` | `vgxSetBlendInfo(&sceGxmBlendInfo)` |
| `glDisable(GL_BLEND)` | `vgxSetBlendMode(VGX_BLEND_NONE)` |
| `glEnable(GL_DEPTH_TEST)` + `glDepthFunc(GL_LEQUAL)` | `vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_LESS_EQUAL)` |
| `glDisable(GL_DEPTH_TEST)` | `vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS)` |
| `glDepthMask(b)` | `vgxSetDepthWrite(b)` |
| `glEnable(GL_CULL_FACE)` + `glCullFace(GL_BACK)` | `vgxSetCullMode(VGX_CULL_BACK)` |
| `glViewport(x, y, w, h)` | `vgxSetViewport(x, y, w, h)` |
| `glScissor` + `glEnable(GL_SCISSOR_TEST)` | `vgxSetScissor(1, x, y, w, h)` |

Points to know:

- **State stays set** across draws and frames, as in GL, except the
  viewport and scissor, which reset to the whole target at every
  `vgxFrameDrawOn`.
- **Front faces** wind counter-clockwise, as GL's default. For a game
  that uses `glFrontFace(GL_CW)`, swap `VGX_CULL_BACK` and
  `VGX_CULL_FRONT`.
- **Viewport and scissor coordinates start at the top left** of the
  target. GL's start at the bottom left, so `y` becomes
  `targetHeight - y - h`.
- **The scissor snaps outward to a 32-pixel grid** (GXM's region clip).
  For a pixel-exact one, draw the rectangle into the stencil buffer and
  test against it.
- **Stencil** starts every scene at 0; there is no call to clear it in
  the middle of one. Draw a quad with `SCE_GXM_STENCIL_OP_ZERO` for that.
- **Depth:** normalized device z from -1 to 1 maps to depth 0 to 1, as in
  GL, so projection matrices carry over.

## Stencil

| vitaGL | vgx |
|---|---|
| `glEnable(GL_STENCIL_TEST)` / `glDisable` | `vgxSetStencilTest(1)` / `(0)` |
| `glStencilFunc(GL_EQUAL, ref, mask)` + `glStencilMask(wmask)` | `vgxSetStencilFunc(VGX_FACE_BOTH, SCE_GXM_STENCIL_FUNC_EQUAL, ref, mask, wmask)` |
| `glStencilOp(sfail, dpfail, dppass)` | `vgxSetStencilOp(VGX_FACE_BOTH, sfail, dpfail, dppass)` |
| `glStencilFuncSeparate`, `glStencilOpSeparate` | the same calls with `VGX_FACE_FRONT` or `VGX_FACE_BACK` |
| `glClear(GL_STENCIL_BUFFER_BIT)` | nothing at the start of a scene (always 0) |

The names match GL's: `GL_KEEP` is `SCE_GXM_STENCIL_OP_KEEP`,
`GL_INCR_WRAP` is `SCE_GXM_STENCIL_OP_INCR_WRAP`, and so on.

## Render to texture

| vitaGL | vgx |
|---|---|
| `glGenFramebuffers` + `glFramebufferTexture2D` | `vgxRenderTargetCreateFromTexture(&rt, &tex, VGX_TARGET_DEPTH)` |
| `glBindFramebuffer(GL_FRAMEBUFFER, fb)` | `vgxFrameDrawOn(rt)` |
| `glBindFramebuffer(GL_FRAMEBUFFER, 0)` | `vgxFrameDrawOn(vgxGetScreen())` |

For edges smoothed with MSAA, set `multisample` in `vgxInitParams` where
the vitaGL code passes `SCE_GXM_MULTISAMPLE_4X` to `vglInitExtended`; a
texture target takes `VGX_TARGET_MSAA_4X` instead, whatever the screen's
mode is.

The texture must be `VGX_TEX_LINEAR` (VRAM is fastest). A frame can
switch targets as often as it needs, but every switch costs GPU time (about
0.8 ms on the Vita), and depth and stencil start over, so group the draws
of a target. Coming back to a target clears it again; call
`vgxRenderTargetSetClear(rt, VGX_CLEAR_DEPTH, 0, 1.0f)` before that to go
on with its picture. Row 0 of the texture is the top of the image, unlike a GL
framebuffer, so drop any v-flip the GL code did when sampling it.
`docs/details.md` has a full example.

## Not in vgx yet

PVRTC textures and float render targets. See "Known
limits" in the README for the full list, including what `vcg` does
not compile yet. If your port needs one of these, please open an issue.

## Making it fast

- **Leave the uniform skip on** (the default): a draw with the same
  program as the draw before and no new uniform values uploads nothing.
- **Many small draws?** Turn on batching with `vgxSetBatching(1)`.
  Consecutive small triangle draws with nothing changed in between become
  one GPU draw.
- **Measure:** build with `-DVGX_PROFILE=ON` (or link `vgx_prof`) and call
  `vgxProfileShowOverlay(1)` for frame time, GPU wait, draw counts,
  uploads and the real clocks on screen. A build with the profiler also
  links `ScePower_stub`.
- **Use vgx2d for 2D.** It batches sprites, shapes and text into few draws.

**Check the clocks first.** Homebrew starts with the GPU at half speed or
less. Ask for the speeds games run at, then read them back:

```c
scePowerSetArmClockFrequency(444);
scePowerSetBusClockFrequency(222);
scePowerSetGpuClockFrequency(222);
scePowerSetGpuXbarClockFrequency(166);
/* the calls return 0 even when a plugin changed the values */
int gpu = scePowerGetGpuClockFrequency(); /* 222? */
```

Overclocking plugins can replace what a game asks for. VSH Menu 3.40
(`vsh.suprx`) without saved settings gave 333 MHz CPU and 111 MHz GPU
whatever the game set, and once more while it ran: Jazz² took 29.5 ms a frame
instead of 18.5. Log the clocks next to every time you measure, and read them
again now and then. vgx's profiler does that for you: tell it what you set
and the overlay warns when a clock is lower.

```c
vgxProfileExpectClocks(444, 222, 222, 166); /* cpu, bus, gpu, crossbar */
```

It also shows `GPU shared?` when something outside the game seems to take GPU
time at every refresh of the screen. It can only tell in a steady scene, such
as a menu, with vsync off and the GPU setting the pace.

## A worked example

`examples/bench/backend_vgl.c` and `examples/bench/backend_vgx.c` draw the
same scenes (sprites from a per-frame vertex array, textured cubes from
static buffers) with vitaGL and with vgx. Reading them side by side shows
every mapping in this guide in working code.
