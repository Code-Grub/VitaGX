include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# vcg on the Vita: one app, title VGXY00001. Holds the source and the
# committed build of every shader in the project that has both, compiles
# them with libvcg and compares.
set(VITA_APP_NAME "vgx vcg on the Vita")
set(VITA_TITLEID  "VGXY00001")
set(VITA_VERSION  "01.00")

set(R ${CMAKE_CURRENT_SOURCE_DIR}/../..)
file(GLOB VCGLIB_SRC ${R}/examples/vcgtest/shaders/v_*.cg ${R}/examples/vcgvert/shaders/*.cg
  ${R}/examples/vcgflow/shaders/*.cg ${R}/examples/vcgports/shaders/*.cg ${R}/examples/bench/shaders/*.cg
  ${R}/shaders/*.cg)
set(VCGLIB_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/table.c)
set(DECLS)
set(ROWS)
set(N 0)
foreach(cg ${VCGLIB_SRC})
  get_filename_component(stem ${cg} NAME_WE)
  get_filename_component(dir ${cg} DIRECTORY)
  if(EXISTS ${dir}/${stem}.gxp)
    foreach(ext cg gxp)
      embed_binary(${dir}/${stem}.${ext} s${N}_${ext} ${CMAKE_CURRENT_BINARY_DIR}/s${N}_${ext}.c)
      list(APPEND VCGLIB_EMBEDDED ${CMAKE_CURRENT_BINARY_DIR}/s${N}_${ext}.c)
      string(APPEND DECLS "extern const unsigned char s${N}_${ext}[]; extern const unsigned int s${N}_${ext}_size;\n")
    endforeach()
    string(APPEND ROWS "\t{ \"${stem}.cg\", s${N}_cg, &s${N}_cg_size, s${N}_gxp, &s${N}_gxp_size },\n")
    math(EXPR N "${N} + 1")
  endif()
endforeach()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/table.c "#include \"${CMAKE_CURRENT_SOURCE_DIR}/table.h\"\n${DECLS}const Shader kShaders[] = {\n${ROWS}};\nconst int kShaderCount = ${N};\n")

add_executable(vgx_vcglib main.c ${VCGLIB_EMBEDDED})
target_compile_options(vgx_vcglib PRIVATE -O2 -Wall -std=gnu11)
target_link_libraries(vgx_vcglib
  vgx_testing
  vcg
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)

vita_create_self(vgx_vcglib.self vgx_vcglib)
vita_create_vpk(vgx_vcglib.vpk ${VITA_TITLEID} vgx_vcglib.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
)
