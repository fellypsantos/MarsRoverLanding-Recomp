# marsrover - ReXGlue Recompiled Project
#
# The SDK package provides rexglue_project and the rexglue_setup_* functions.

cmake_minimum_required(VERSION 3.25)
project(marsrover LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if (REXSDK_DIR)
  add_subdirectory("${REXSDK_DIR}" rexglue-sdk)
else ()
  find_package(rexglue 0.13.1 REQUIRED CONFIG)
endif ()
rexglue_project(marsrover OUTPUT_DIR generated/default)

# Host sources. src/main.cpp stays on the executable.
set(MARSROVER_HOST_SOURCES src/marsrover_hooks.cpp src/marsrover_ldi.cpp
    src/marsrover_skeleton.cpp src/marsrover_probe.cpp src/marsrover_probe_list.cpp
    src/marsrover_quickstart.cpp src/marsrover_pad.cpp src/marsrover_menunav.cpp
    src/marsrover_kinect.cpp src/marsrover_depth.cpp src/marsrover_shutdown.cpp
    src/marsrover_settings.cpp src/marsrover_cutscene.cpp src/marsrover_stubs.cpp
    src/marsrover_quietfs.cpp src/marsrover_fps.cpp src/marsrover_scriptdump.cpp)

# LZX decoder from libmspack (LGPL 2.1), for the kernel LDI imports.
add_library(marsrover_lzx STATIC third_party/libmspack/lzxd.c)
target_include_directories(marsrover_lzx PUBLIC third_party/libmspack)
target_compile_definitions(marsrover_lzx PRIVATE HAVE_INTTYPES_H=1)

# OBJECT and never STATIC, an archive drops the REX_EXPORT symbols.
add_library(marsrover_common OBJECT ${MARSROVER_HOST_SOURCES})
rexglue_setup_host_library(marsrover_common)
target_link_libraries(marsrover_common PUBLIC marsrover_lzx)

if (WIN32)
  add_executable(marsrover WIN32 src/main.cpp)
else ()
  add_executable(marsrover src/main.cpp)
endif ()

rexglue_setup_target(marsrover)
target_link_libraries(marsrover PRIVATE marsrover_common)

# Linker map (Release): turns host addresses from [shutdown] stack samples into sub_XXXXXXXX.
if (WIN32)
  target_link_options(marsrover PRIVATE "$<$<CONFIG:Release>:LINKER:/MAP>")
endif ()
