include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# GPU memory test pack: one app, title VGXA00001. Draws with vgx2d only.
set(VITA_APP_NAME "vgx memory tests")
set(VITA_TITLEID  "VGXA00001")
set(VITA_VERSION  "01.00")

add_executable(vgx_memtest main.c)
target_compile_options(vgx_memtest PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_memtest
  vgx_testing
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)

vita_create_self(vgx_memtest.self vgx_memtest)
vita_create_vpk(vgx_memtest.vpk ${VITA_TITLEID} vgx_memtest.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
