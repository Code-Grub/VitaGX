cmake_minimum_required(VERSION 3.16)

# The vgx starter. Copy this folder, then change these three.
set(APP_NAME    "vgx starter")
set(APP_TITLEID "VGXZ00001") # 4 letters and 5 digits, not used by another app
set(APP_VERSION "01.00")

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Set VITASDK to where VitaSDK is installed")
  endif()
endif()

# VitaSDK's vita-pack-vpk stops with "Access violation" and no reason there
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND
   "${CMAKE_CURRENT_SOURCE_DIR}${CMAKE_CURRENT_BINARY_DIR}" MATCHES " ")
  message(FATAL_ERROR "The path of this folder has a space in it, and VitaSDK can't make a .vpk there: "
                      "${CMAKE_CURRENT_SOURCE_DIR}\nMove the folder, for example to C:/dev/mygame")
endif()

project(vgx_starter C)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

add_executable(${PROJECT_NAME} main.c)
target_compile_options(${PROJECT_NAME} PRIVATE -O2 -Wall)

# vgx: from VitaSDK if it is installed there, or from an unpacked release:
#   cmake -S . -B build -DVGX_DIR=path/to/vgx-0.6.0
# In its place in such a release it finds that by itself.
get_filename_component(HERE ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
if(NOT EXISTS ${HERE}/lib/libvgx.a OR NOT EXISTS ${HERE}/include/vgx.h)
  set(HERE "")
endif()
set(VGX_DIR "${HERE}" CACHE PATH "An unpacked vgx release; empty: vgx is in VitaSDK")
if(VGX_DIR)
  target_include_directories(${PROJECT_NAME} PRIVATE ${VGX_DIR}/include)
  target_link_directories(${PROJECT_NAME} PRIVATE ${VGX_DIR}/lib)
endif()
target_link_libraries(${PROJECT_NAME}
  vgx
  SceGxm_stub
  SceDisplay_stub
  SceCtrl_stub
  m
)

# The shaders: compiled with vcg when it is there, which is in the release's
# tools/windows, or built from vgx's tools/vcg. Without it the .gxp files next
# to the .cg are used, and changes to a .cg do nothing.
find_program(VCG vcg HINTS ${VGX_DIR}/tools/windows NO_CMAKE_FIND_ROOT_PATH)
if(NOT VCG)
  message(STATUS "vcg not found: using the compiled shaders in shaders/. To change a shader, pass -DVCG=path/to/vcg")
endif()
set(SHADERS sprite_v sprite_f)
set(FILES)
set(GXPS)
foreach(s ${SHADERS})
  set(cg ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${s}.cg)
  if(VCG)
    set(gxp ${CMAKE_CURRENT_BINARY_DIR}/${s}.gxp)
    add_custom_command(OUTPUT ${gxp} COMMAND ${VCG} ${cg} -o ${gxp} DEPENDS ${cg} VERBATIM)
  else()
    set(gxp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${s}.gxp)
  endif()
  list(APPEND GXPS ${gxp})
  list(APPEND FILES FILE ${gxp} shaders/${s}.gxp)
endforeach()
add_custom_target(${PROJECT_NAME}_shaders DEPENDS ${GXPS})

vita_create_self(${PROJECT_NAME}.self ${PROJECT_NAME})
vita_create_vpk(${PROJECT_NAME}.vpk ${APP_TITLEID} ${PROJECT_NAME}.self
  VERSION ${APP_VERSION}
  NAME ${APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
  FILE data/picture.tga data/picture.tga
  ${FILES}
)
add_dependencies(${PROJECT_NAME} ${PROJECT_NAME}_shaders)
