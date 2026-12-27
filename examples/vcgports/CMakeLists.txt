include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# Shaders in the styles ports use, checked against their source: one app,
# title VGXQ00001. cases.bin is made from tools/vcg/tests/features by
#   hwcases cases.bin 24 SHADER.cg...
# (a target of tools/vcg, see tests/hwcases.c), so this build needs no host
# tools.
set(VITA_APP_NAME "vgx ports shaders")
set(VITA_TITLEID  "VGXQ00001")
set(VITA_VERSION  "01.00")

file(GLOB VCGPORTS_FILES ${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.gxp)
set(VCGPORTS_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/cases_bin.c)
embed_binary(${CMAKE_CURRENT_SOURCE_DIR}/cases.bin cases_bin ${CMAKE_CURRENT_BINARY_DIR}/cases_bin.c)
foreach(gxp ${VCGPORTS_FILES})
  get_filename_component(stem ${gxp} NAME_WE)
  embed_binary(${gxp} ${stem}_gxp ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
  list(APPEND VCGPORTS_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/${stem}_gxp.c)
endforeach()

add_executable(vgx_vcgports main.c ${VCGPORTS_EMBEDDED})
target_compile_options(vgx_vcgports PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_vcgports
  vgx_testing
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)

vita_create_self(vgx_vcgports.self vgx_vcgports)
vita_create_vpk(vgx_vcgports.vpk ${VITA_TITLEID} vgx_vcgports.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
