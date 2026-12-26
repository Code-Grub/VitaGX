include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# MSAA test pack: one app, title VGXE00001. Uses only the vgx API with
# vita2d's compiled color shaders, unchanged.
set(VITA_APP_NAME "vgx MSAA tests")
set(VITA_TITLEID  "VGXE00001")
set(VITA_VERSION  "01.00")

set(MSAA_SHADERS
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_v.gxp
  ${CMAKE_CURRENT_SOURCE_DIR}/../cube/shaders/color_f.gxp
)

set(MSAA_EMBEDDED)
foreach(gxp ${MSAA_SHADERS})
  get_filename_component(stem ${gxp} NAME_WE)
  embed_binary(${gxp} ${stem}_gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND MSAA_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

add_executable(vgx_msaa main.c ${MSAA_EMBEDDED})
target_compile_options(vgx_msaa PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_msaa
  vgx_testing
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)

vita_create_self(vgx_msaa.self vgx_msaa)
vita_create_vpk(vgx_msaa.vpk ${VITA_TITLEID} vgx_msaa.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
