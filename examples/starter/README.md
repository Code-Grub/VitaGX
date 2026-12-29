# vgx starter

A small program to begin a game or a port with. It loads a picture and two
shaders from files and draws the picture where the left stick moves it. START
quits.

**It shows the Vita GX logo while it loads.** To leave the logo out, set
`SHOW_SPLASH` to 0 at the top of `main.c`. vgx itself never shows it unless a
game asks for it.

Copy this folder anywhere without a space in the path (VitaSDK can't make a
`.vpk` there); it needs nothing else from the repository.

## Build it

You need [VitaSDK](https://vitasdk.org), with `VITASDK` set and
`$VITASDK/bin` on your `PATH`, and vgx, one of these ways:

- **From a [release](https://github.com/Code-Grub/VitaGX/releases/latest):**
  unpack `vgx-….zip` and say where it is. On Windows this also finds `vcg`.
  In `examples/starter` of the unpacked release you can leave `VGX_DIR` out.

  ```sh
  cmake -S . -B build -DVGX_DIR=path/to/vgx-0.6.0
  cmake --build build
  ```

- **Installed in VitaSDK:** leave `VGX_DIR` out.

Copy `build/vgx_starter.vpk` to the Vita and install it with VitaShell.

## Make it yours

| To change | Where |
|---|---|
| Name, title ID, version | the top of `CMakeLists.txt` |
| Picture | `data/picture.tga`: 32-bit, uncompressed, top row first |
| Shaders | `shaders/*.cg`, compiled with `vcg` when you build |
| What is loaded | `read_files` for files, `make_graphics` for textures and shaders |
| What is drawn | the loop in `main` |

Add files with more `FILE from to` lines in `CMakeLists.txt`; the program
finds them under `app0:`.

`vcg` compiles the shaders. Without it the ready-made `.gxp` files are used,
and your changes to a `.cg` do nothing. Pass `-DVCG=path/to/vcg` if CMake
doesn't find it.

## The logo while loading

With `SHOW_SPLASH` at 1 the logo is there in place of a black screen, for as
long as loading takes and at least 1.5 seconds. That is longer than this small
program needs: it loads in 0.3 seconds without the logo. A game that loads for
a few seconds takes 0.5 to 0.8 seconds more with it. It needs vgx 0.6.0 or
newer; with 0 the starter builds with older ones too.

`load_behind_splash` in `main.c` shows how: files are read on a thread of their
own, and what calls vgx goes through `vgxSplashCall`.

## License

zlib, like vgx: use it for anything, also closed source.
