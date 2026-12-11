# Mars Rover Landing PC launcher (step 6.8). Built once by the maintainers and
# shipped prebuilt in the starter zip; it holds no game code.
#   launcher\build.ps1 builds it and copies "Mars Rover Launcher.exe" to the root.
cmake_minimum_required(VERSION 3.25)
project(marsrover_launcher LANGUAGES C CXX RC)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static C runtime: the launcher must start on a PC without the VC++ runtime,
# before it installs any tools.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# zstd decoder (BSD), for LLVM's .tar.zst.
set(ZSTD_DIR third_party/zstd)
add_library(launcher_zstd STATIC
  ${ZSTD_DIR}/common/debug.c ${ZSTD_DIR}/common/entropy_common.c ${ZSTD_DIR}/common/error_private.c
  ${ZSTD_DIR}/common/fse_decompress.c ${ZSTD_DIR}/common/xxhash.c ${ZSTD_DIR}/common/zstd_common.c
  ${ZSTD_DIR}/decompress/huf_decompress.c ${ZSTD_DIR}/decompress/zstd_ddict.c
  ${ZSTD_DIR}/decompress/zstd_decompress.c ${ZSTD_DIR}/decompress/zstd_decompress_block.c)
target_include_directories(launcher_zstd PUBLIC ${ZSTD_DIR} PRIVATE ${ZSTD_DIR}/common)
target_compile_definitions(launcher_zstd PRIVATE ZSTD_DISABLE_ASM)

set(IMGUI_DIR third_party/imgui)
add_executable(marsrover_launcher WIN32
  src/main.cpp src/tasks.cpp src/prepare.cpp src/util.cpp src/archive.cpp src/gamesettings.cpp src/launcher.rc src/launcher.manifest
  ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/backends/imgui_impl_win32.cpp ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
target_include_directories(marsrover_launcher PRIVATE src ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_compile_definitions(marsrover_launcher PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
  IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_link_libraries(marsrover_launcher PRIVATE launcher_zstd d3d11 dxgi d3dcompiler bcrypt winhttp shell32 ole32 dwmapi)
set_target_properties(marsrover_launcher PROPERTIES OUTPUT_NAME "Mars Rover Launcher")
