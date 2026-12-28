# Host tests of vgx's draw path, built with the host compiler against
# VitaSDK's headers and stand-in GXM functions.
#   cmake -S tests/host -B build-host -DVITASDK=$VITASDK
#   cmake --build build-host && ctest --test-dir build-host
cmake_minimum_required(VERSION 3.10)
project(vgx_host_tests C)

if(NOT VITASDK)
  set(VITASDK $ENV{VITASDK})
endif()
if(NOT VITASDK)
  message(FATAL_ERROR "Set VITASDK (only its headers are used)")
endif()

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
function(host_test name)
  add_executable(${name} ${ARGN} standins.c)
  target_include_directories(${name} PRIVATE
    ${ROOT}/include ${ROOT}/src ${ROOT}/examples/common ${VITASDK}/arm-vita-eabi/include)
  target_compile_options(${name} PRIVATE -std=gnu11 -Wall -Wextra -fsanitize=address,undefined)
  target_link_options(${name} PRIVATE -fsanitize=address,undefined)
  target_link_libraries(${name} m)
endfunction()

enable_testing()

host_test(draw_state_test draw_state_test.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c)
add_test(NAME draw_state COMMAND draw_state_test)

# Stencil state: what reaches GXM per face, and (with the profiler built
# in) that the overlay leaves it as it was.
host_test(stencil_test stencil_test.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c)
add_test(NAME stencil COMMAND stencil_test)
host_test(stencil_prof_test stencil_test.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c)
target_compile_definitions(stencil_prof_test PRIVATE VGX_PROFILE=1)
add_test(NAME stencil_prof COMMAND stencil_prof_test)

# The profiler's warnings: low clocks, and a GPU shared with something else.
host_test(profile_test profile_test.c ${ROOT}/src/vgx_profile.c)
target_compile_definitions(profile_test PRIVATE VGX_PROFILE=1)
add_test(NAME profile COMMAND profile_test)

# The real frame code: the stencil clear, and that the clear quad is not
# drawn through the last scene's stencil state.
host_test(core_clear_test core_clear_test.c
  ${ROOT}/src/vgx_core.c ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c)
target_compile_definitions(core_clear_test PRIVATE STANDIN_REAL_CORE=1)
add_test(NAME core_clear COMMAND core_clear_test)

# Texture memory: sizes, and where the uploads put texels and DXT blocks.
host_test(texture_test texture_test.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c ${ROOT}/src/vgx_texture.c)
add_test(NAME texture COMMAND texture_test)

# GPU memory: sharing kernel blocks, on stand-in ones.
add_executable(mem_test mem_test.c memblocks.c ${ROOT}/src/vgx_mem.c)
target_include_directories(mem_test PRIVATE ${ROOT}/include ${ROOT}/src ${ROOT}/examples/common ${VITASDK}/arm-vita-eabi/include)
target_compile_options(mem_test PRIVATE -std=gnu11 -Wall -Wextra -fsanitize=address,undefined)
target_link_options(mem_test PRIVATE -fsanitize=address,undefined)
add_test(NAME mem COMMAND mem_test)

# The splash that hides loading times, with real threads.
find_package(Threads REQUIRED)
add_executable(splash_load_test splash_load_test.c ${ROOT}/src/vgx_splash.c ${ROOT}/src/vgx_splash_pose.c)
target_include_directories(splash_load_test PRIVATE ${ROOT}/include ${ROOT}/src ${ROOT}/examples/common ${VITASDK}/arm-vita-eabi/include)
target_compile_options(splash_load_test PRIVATE -std=gnu11 -Wall -Wextra -fsanitize=address,undefined)
target_link_options(splash_load_test PRIVATE -fsanitize=address,undefined)
target_link_libraries(splash_load_test Threads::Threads m)
add_test(NAME splash_load COMMAND splash_load_test)

# Draw batching and the uniform skip: batched and plain runs give the
# same triangles; which draws upload uniforms.
host_test(batch_test batch_test.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c ${ROOT}/src/vgx_texture.c)
add_test(NAME batch COMMAND batch_test)

# vgx2d on the real draw path, with the real default font data.
host_test(sprite2d_test sprite2d_test.c
  ${ROOT}/src/vgx_2d.c ${ROOT}/src/vgx_font8x16.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c ${ROOT}/src/vgx_texture.c)
add_test(NAME sprite2d COMMAND sprite2d_test)

# The 2D test pack itself (examples/sprite2d/main.c) on a software
# stand-in for the GPU (sim2d.c): checks the pack's own expectations.
add_executable(sim2d_sprite2d ${ROOT}/examples/sprite2d/main.c sim2d.c
  ${ROOT}/src/vgx_2d.c ${ROOT}/src/vgx_font8x16.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c ${ROOT}/src/vgx_texture.c)
target_include_directories(sim2d_sprite2d PRIVATE
  ${ROOT}/include ${ROOT}/src ${ROOT}/examples/common ${VITASDK}/arm-vita-eabi/include)
target_compile_options(sim2d_sprite2d PRIVATE -std=gnu11 -Wall -Wno-unused-parameter -fsanitize=address,undefined)
target_link_options(sim2d_sprite2d PRIVATE -fsanitize=address,undefined)
target_link_libraries(sim2d_sprite2d m)
add_test(NAME sim2d_sprite2d COMMAND sim2d_sprite2d)

# The stencil test pack (examples/stencil/main.c) on the same stand-in.
add_executable(sim2d_stencil ${ROOT}/examples/stencil/main.c sim2d.c
  ${ROOT}/src/vgx_2d.c ${ROOT}/src/vgx_font8x16.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c ${ROOT}/src/vgx_texture.c)
target_include_directories(sim2d_stencil PRIVATE
  ${ROOT}/include ${ROOT}/src ${ROOT}/examples/common ${VITASDK}/arm-vita-eabi/include)
target_compile_options(sim2d_stencil PRIVATE -std=gnu11 -Wall -Wno-unused-parameter -fsanitize=address,undefined)
target_link_options(sim2d_stencil PRIVATE -fsanitize=address,undefined)
target_link_libraries(sim2d_stencil m)
add_test(NAME sim2d_stencil COMMAND sim2d_stencil)

# The DXT texture test pack (examples/dxt/main.c) on the same stand-in.
add_executable(sim2d_dxt ${ROOT}/examples/dxt/main.c sim2d.c
  ${ROOT}/src/vgx_2d.c ${ROOT}/src/vgx_font8x16.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c ${ROOT}/src/vgx_texture.c)
target_include_directories(sim2d_dxt PRIVATE
  ${ROOT}/include ${ROOT}/src ${ROOT}/examples/common ${VITASDK}/arm-vita-eabi/include)
target_compile_options(sim2d_dxt PRIVATE -std=gnu11 -Wall -Wno-unused-parameter -fsanitize=address,undefined)
target_link_options(sim2d_dxt PRIVATE -fsanitize=address,undefined)
target_link_libraries(sim2d_dxt m)
add_test(NAME sim2d_dxt COMMAND sim2d_dxt)

# The mipmap test pack (examples/mipmap/main.c) on the same stand-in.
add_executable(sim2d_mipmap ${ROOT}/examples/mipmap/main.c sim2d.c
  ${ROOT}/src/vgx_2d.c ${ROOT}/src/vgx_font8x16.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c ${ROOT}/src/vgx_texture.c)
target_include_directories(sim2d_mipmap PRIVATE
  ${ROOT}/include ${ROOT}/src ${ROOT}/examples/common ${VITASDK}/arm-vita-eabi/include)
target_compile_options(sim2d_mipmap PRIVATE -std=gnu11 -Wall -Wno-unused-parameter -fsanitize=address,undefined)
target_link_options(sim2d_mipmap PRIVATE -fsanitize=address,undefined)
target_link_libraries(sim2d_mipmap m)
add_test(NAME sim2d_mipmap COMMAND sim2d_mipmap)

# The MSAA test pack (examples/msaa/main.c) on the same stand-in.
add_executable(sim2d_msaa ${ROOT}/examples/msaa/main.c sim2d.c
  ${ROOT}/src/vgx_2d.c ${ROOT}/src/vgx_font8x16.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c ${ROOT}/src/vgx_texture.c)
target_include_directories(sim2d_msaa PRIVATE
  ${ROOT}/include ${ROOT}/src ${ROOT}/examples/common ${VITASDK}/arm-vita-eabi/include)
target_compile_options(sim2d_msaa PRIVATE -O2 -std=gnu11 -Wall -Wno-unused-parameter -fsanitize=address,undefined)
target_link_options(sim2d_msaa PRIVATE -fsanitize=address,undefined)
target_link_libraries(sim2d_msaa m)
add_test(NAME sim2d_msaa COMMAND sim2d_msaa)

# The render to texture test pack (examples/rtt/main.c) on the same stand-in.
add_executable(sim2d_rtt ${ROOT}/examples/rtt/main.c sim2d.c
  ${ROOT}/src/vgx_2d.c ${ROOT}/src/vgx_font8x16.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c ${ROOT}/src/vgx_texture.c)
target_include_directories(sim2d_rtt PRIVATE
  ${ROOT}/include ${ROOT}/src ${ROOT}/examples/common ${VITASDK}/arm-vita-eabi/include)
target_compile_options(sim2d_rtt PRIVATE -O2 -std=gnu11 -Wall -Wno-unused-parameter -fsanitize=address,undefined)
target_link_options(sim2d_rtt PRIVATE -fsanitize=address,undefined)
target_link_libraries(sim2d_rtt m)
add_test(NAME sim2d_rtt COMMAND sim2d_rtt)

# The palette texture test pack (examples/palette/main.c) on the same
# stand-in, with the real vgx_mem.c: palettes need its alignment.
add_executable(sim2d_palette ${ROOT}/examples/palette/main.c sim2d.c memblocks.c
  ${ROOT}/src/vgx_2d.c ${ROOT}/src/vgx_font8x16.c ${ROOT}/src/vgx_mem.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c ${ROOT}/src/vgx_texture.c)
target_include_directories(sim2d_palette PRIVATE
  ${ROOT}/include ${ROOT}/src ${ROOT}/examples/common ${VITASDK}/arm-vita-eabi/include)
target_compile_definitions(sim2d_palette PRIVATE SIM_REAL_MEM=1)
target_compile_options(sim2d_palette PRIVATE -O2 -std=gnu11 -Wall -Wno-unused-parameter -fsanitize=address,undefined)
target_link_options(sim2d_palette PRIVATE -fsanitize=address,undefined)
target_link_libraries(sim2d_palette m)
add_test(NAME sim2d_palette COMMAND sim2d_palette)

# The memory test pack (examples/memtest/main.c) on the same stand-in, with
# the real vgx_mem.c.
add_executable(sim2d_memtest ${ROOT}/examples/memtest/main.c sim2d.c memblocks.c
  ${ROOT}/src/vgx_2d.c ${ROOT}/src/vgx_font8x16.c ${ROOT}/src/vgx_mem.c
  ${ROOT}/src/vgx_draw.c ${ROOT}/src/vgx_program.c ${ROOT}/src/vgx_texture.c)
target_include_directories(sim2d_memtest PRIVATE
  ${ROOT}/include ${ROOT}/src ${ROOT}/examples/common ${VITASDK}/arm-vita-eabi/include)
target_compile_definitions(sim2d_memtest PRIVATE SIM_REAL_MEM=1)
target_compile_options(sim2d_memtest PRIVATE -std=gnu11 -Wall -Wno-unused-parameter -fsanitize=address,undefined)
target_link_options(sim2d_memtest PRIVATE -fsanitize=address,undefined)
target_link_libraries(sim2d_memtest m)
add_test(NAME sim2d_memtest COMMAND sim2d_memtest)

# The vcg M4 test pack (examples/vcgflow/main.c) with its real shaders run
# per pixel on gxptool's host evaluator (simflow.c): checks the pack's own
# expectations against the compiled shaders.
set(GXPTOOL ${ROOT}/tools/gxptool)
set(FLOW_GXP)
file(GLOB FLOW_SHADERS ${ROOT}/examples/vcgflow/shaders/*.gxp ${ROOT}/examples/vcgflow/shaders/probes/*.gxp)
list(APPEND FLOW_SHADERS ${GXPTOOL}/testdata/sdl/texture_f.gxp ${GXPTOOL}/testdata/classicube/textured_alpha_none_f.gxp)
foreach(gxp ${FLOW_SHADERS})
  get_filename_component(stem ${gxp} NAME_WE)
  set(out ${CMAKE_CURRENT_BINARY_DIR}/flow_${stem}_gxp.c)
  file(READ ${gxp} hex HEX)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," hex "${hex}")
  file(WRITE ${out} "const unsigned char ${stem}_gxp[] __attribute__((aligned(16))) = {${hex}};\n")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${gxp})
  list(APPEND FLOW_GXP ${out})
endforeach()
# gxptool's code built without VitaSDK's headers (it uses the host's libc).
add_library(flow_gxptool STATIC ${GXPTOOL}/mem.c ${GXPTOOL}/gxp.c ${GXPTOOL}/usse.c ${GXPTOOL}/gxptext.c ${GXPTOOL}/eval.c)
target_compile_options(flow_gxptool PRIVATE -std=c99 -O2)
add_executable(simflow_vcgflow ${ROOT}/examples/vcgflow/main.c simflow.c ${FLOW_GXP})
target_include_directories(simflow_vcgflow PRIVATE
  ${ROOT}/include ${ROOT}/examples/common ${GXPTOOL} ${VITASDK}/arm-vita-eabi/include)
target_compile_definitions(simflow_vcgflow PRIVATE REPEATS=2 REPEATS_FULL=1)
target_compile_options(simflow_vcgflow PRIVATE -std=gnu11 -O2 -Wall -Wno-unused-parameter)
target_link_libraries(simflow_vcgflow flow_gxptool m)
add_test(NAME simflow_vcgflow COMMAND simflow_vcgflow)
# Every counted test must pass; the evaluator refuses probes 20 and 21 (kill
# u27_0 values not confirmed on hardware), which then show as not run.
set_tests_properties(simflow_vcgflow PROPERTIES
  PASS_REGULAR_EXPRESSION "DONE: 22 of 22 passed"
  FAIL_REGULAR_EXPRESSION "pixels wrong|FAIL on the result frame")

# The maths test pack's checks (examples/mathtest/mathcheck.c) on this PC:
# the C versions only.
add_executable(mathcheck_host mathcheck_main.c ${ROOT}/examples/mathtest/mathcheck.c
  ${ROOT}/src/vgx_math.c ${ROOT}/src/vgx_math_neon.c)
target_include_directories(mathcheck_host PRIVATE ${ROOT}/include ${ROOT}/src ${ROOT}/examples/mathtest)
target_compile_options(mathcheck_host PRIVATE -std=gnu11 -O2 -Wall -Wextra -fsanitize=address,undefined)
target_link_options(mathcheck_host PRIVATE -fsanitize=address,undefined)
target_link_libraries(mathcheck_host m)
add_test(NAME mathcheck_host COMMAND mathcheck_host)

# The same checks built for ARMv7 with NEON and run on qemu-arm's Cortex-A9,
# so the NEON versions (intrinsics and vgx_math_neon_asm.S) run too. Needs
# an arm-linux-gnueabihf cross compiler and qemu-arm (Debian and Ubuntu:
# gcc-arm-linux-gnueabihf, qemu-user); skipped when either is missing.
find_program(ARM_LINUX_CC arm-linux-gnueabihf-gcc)
find_program(QEMU_ARM qemu-arm)
if(ARM_LINUX_CC AND QEMU_ARM)
  set(MC_SRC ${CMAKE_CURRENT_SOURCE_DIR}/mathcheck_main.c ${ROOT}/examples/mathtest/mathcheck.c
    ${ROOT}/src/vgx_math.c ${ROOT}/src/vgx_math_neon.c ${ROOT}/src/vgx_math_neon_asm.S)
  add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/mathcheck_arm
    COMMAND ${ARM_LINUX_CC} -std=gnu11 -O2 -Wall -Wextra -Wno-format-truncation
      -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -static
      -I${ROOT}/include -I${ROOT}/src -I${ROOT}/examples/mathtest
      ${MC_SRC} -lm -o ${CMAKE_CURRENT_BINARY_DIR}/mathcheck_arm
    DEPENDS ${MC_SRC} ${ROOT}/include/vgx_math.h ${ROOT}/src/vgx_math_internal.h
      ${ROOT}/examples/mathtest/mathcheck.h
    VERBATIM)
  add_custom_target(mathcheck_arm_build ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/mathcheck_arm)
  add_test(NAME mathcheck_neon_qemu COMMAND ${QEMU_ARM} -cpu cortex-a9 ${CMAKE_CURRENT_BINARY_DIR}/mathcheck_arm)
  set_tests_properties(mathcheck_neon_qemu PROPERTIES
    PASS_REGULAR_EXPRESSION "public functions use neon"
    FAIL_REGULAR_EXPRESSION "FAIL")
else()
  message(STATUS "arm-linux-gnueabihf-gcc or qemu-arm not found: NEON maths checks skipped")
endif()
