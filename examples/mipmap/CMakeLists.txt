include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# Mipmap test pack: one app, title VGXI00001. Draws with vgx2d, and the
# receding plane with vita2d's compiled texture shaders, unchanged.
set(VITA_APP_NAME "vgx mipmap tests")
set(VITA_TITLEID  "VGXI00001")
set(VITA_VERSION  "01.00")

set(MIPMAP_EMBEDDED)
foreach(gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../shadertest/shaders/texture_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gxptool/testdata/vita2d/texture_tint_f.gxp)
  get_filename_component(stem ${gxp} NAME_WE)
  embed_binary(${gxp} ${stem}_gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND MIPMAP_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

add_executable(vgx_mipmap main.c ${MIPMAP_EMBEDDED})
target_compile_options(vgx_mipmap PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_mipmap
  vgx_testing
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)

vita_create_self(vgx_mipmap.self vgx_mipmap)
vita_create_vpk(vgx_mipmap.vpk ${VITA_TITLEID} vgx_mipmap.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
