include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# Palette texture test pack: one app, title VGXO00001. Draws with vgx2d only.
set(VITA_APP_NAME "vgx palette tests")
set(VITA_TITLEID  "VGXO00001")
set(VITA_VERSION  "01.00")

add_executable(vgx_palette main.c)
target_compile_options(vgx_palette PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_palette
  vgx_testing
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)

vita_create_self(vgx_palette.self vgx_palette)
vita_create_vpk(vgx_palette.vpk ${VITA_TITLEID} vgx_palette.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
