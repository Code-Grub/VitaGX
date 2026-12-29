# vgx starter

A small program to begin a game or a port with. It loads a picture and two
shaders from files and draws the picture where the left stick moves it. START
quits.

Copy this folder anywhere without a space in the path (VitaSDK can't make a
`.vpk` there); it needs nothing else from the repository.

## Build it

You need [VitaSDK](https://vitasdk.org), with `VITASDK` set and
`$VITASDK/bin` on your `PATH`, and vgx, one of these ways:

- **From a [release](https://github.com/Code-Grub/VitaGX/releases/latest):**
  unpack `vgx-….zip` and say where it is. On Windows this also finds `vcg`.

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

Off. A black screen shows while the game loads, as in any program. To show the
Vita GX logo instead, set `SHOW_SPLASH` to 1 at the top of `main.c`. It needs
vgx 0.6.0 or newer.

## License

zlib, like vgx: use it for anything, also closed source.
