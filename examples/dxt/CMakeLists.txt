include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# DXT texture test pack: one app, title VGXU00001. Draws with vgx2d only.
set(VITA_APP_NAME "vgx DXT texture tests")
set(VITA_TITLEID  "VGXU00001")
set(VITA_VERSION  "01.00")

add_executable(vgx_dxt main.c)
target_compile_options(vgx_dxt PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_dxt
  vgx_testing
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)

vita_create_self(vgx_dxt.self vgx_dxt)
vita_create_vpk(vgx_dxt.vpk ${VITA_TITLEID} vgx_dxt.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
