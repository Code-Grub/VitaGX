include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# vitaGL on vcgshark (title VGXK00001), and the same program on vitaShaRK
# with Sony's compiler (VGXK00002) to compare with. Made only when VitaSDK's
# vitaGL package is installed (vdpm vitaGL). Test tools that link LGPL code:
# never shipped with vgx.
find_library(VCGSHARK_VITAGL_LIB vitaGL)
if(NOT VCGSHARK_VITAGL_LIB)
  message(STATUS "vitaGL not found: skipping the vcgshark test")
  return()
endif()

set(VCGSHARK_WRAP -Wl,--gc-sections -Wl,--wrap=sceIoOpen -Wl,--wrap=sceIoMkdir -Wl,--wrap=shark_compile_shader_extended)
set(VCGSHARK_SYSTEM mathneon taihen_stub SceKernelDmacMgr_stub SceGxm_stub SceDisplay_stub SceCtrl_stub SceAppMgr_stub
  SceCommonDialog_stub SceSysmodule_stub SceIofilemgr_stub SceAppUtil_stub stdc++ pthread m)

add_executable(vgx_vcgshark main.c ../common/vgx_test.c)
target_include_directories(vgx_vcgshark PRIVATE ../common ../../include ../../src)
target_compile_definitions(vgx_vcgshark PRIVATE USE_VCG)
target_compile_options(vgx_vcgshark PRIVATE -O2 -Wall -std=gnu11 -ffunction-sections)
# 8 KB more code: without it the code ends just before a 64 KiB boundary, where
# vita-elf-create crashes (docs/details.md)
target_compile_definitions(vgx_vcgshark PRIVATE CODE_PAD=8192)
target_link_libraries(vgx_vcgshark ${VCGSHARK_WRAP} vitaGL vcgshark vcg ${VCGSHARK_SYSTEM})
vita_create_self(vgx_vcgshark.self vgx_vcgshark)
vita_create_vpk(vgx_vcgshark.vpk VGXK00001 vgx_vcgshark.self
  VERSION "01.00"
  NAME "vgx vcgshark"
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
# its own directory: vita_create_vpk keeps per-directory state
add_subdirectory(vitashark)
