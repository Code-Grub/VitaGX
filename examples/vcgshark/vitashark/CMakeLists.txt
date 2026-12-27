# The comparison build. See ../CMakeLists.txt.
set(D ${CMAKE_CURRENT_SOURCE_DIR}/..)
add_executable(vgx_vitashark ${D}/main.c ${D}/../common/vgx_test.c)
target_include_directories(vgx_vitashark PRIVATE ${D}/../common ${D}/../../include ${D}/../../src)
target_compile_options(vgx_vitashark PRIVATE -O2 -Wall -std=gnu11 -ffunction-sections)
target_link_libraries(vgx_vitashark ${VCGSHARK_WRAP} vitaGL vitashark SceShaccCgExt SceShaccCg_stub ${VCGSHARK_SYSTEM})
vita_create_self(vgx_vitashark.self vgx_vitashark)
set(VITA_PACK_VPK_FLAGS "")
set(VITA_MKSFOEX_FLAGS "")
vita_create_vpk(vgx_vitashark.vpk VGXK00002 vgx_vitashark.self
  VERSION "01.00"
  NAME "vgx vcgshark (vitaShaRK)"
  FILE ../sce_sys/icon0.png sce_sys/icon0.png
)
