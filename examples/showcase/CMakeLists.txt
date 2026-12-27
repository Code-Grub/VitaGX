include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# The showcase: four scenes, title VGXG00001. Its shaders are built from
# shaders/*.cg by tools/vcg.
set(VITA_APP_NAME "Vita GX showcase")
set(VITA_TITLEID  "VGXG00001")
set(VITA_VERSION  "01.00")

set(SHOWCASE_EMBEDDED)
foreach(stem scene_v scene_f floor_v floor_f depth_v depth_f glow_v glow_f screen_v blur_f compose_f)
  embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/shaders/${stem}.gxp ${stem}_gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND SHOWCASE_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

add_executable(vgx_showcase main.c ${SHOWCASE_EMBEDDED})
target_compile_options(vgx_showcase PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_showcase
  vgx_testing
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  ScePower_stub
  m
)
target_link_options(vgx_showcase PRIVATE -Wl,--gc-sections)

vita_create_self(vgx_showcase.self vgx_showcase)
vita_create_vpk(vgx_showcase.vpk ${VITA_TITLEID} vgx_showcase.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
