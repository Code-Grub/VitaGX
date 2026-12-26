include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# Stencil test pack: one app, title VGXN00001. Uses only the vgx API with
# vita2d's compiled color shaders, unchanged.
set(VITA_APP_NAME "vgx stencil tests")
set(VITA_TITLEID  "VGXN00001")
set(VITA_VERSION  "01.00")

set(STENCIL_SHADERS
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_f.gxp
)

set(STENCIL_EMBEDDED)
foreach(gxp ${STENCIL_SHADERS})
  get_filename_component(stem ${gxp} NAME_WE)
  embed_binary(${gxp} ${stem}_gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND STENCIL_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

add_executable(vgx_stencil main.c ${STENCIL_EMBEDDED})
target_compile_options(vgx_stencil PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_stencil
  vgx_testing
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)

vita_create_self(vgx_stencil.self vgx_stencil)
vita_create_vpk(vgx_stencil.vpk ${VITA_TITLEID} vgx_stencil.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
