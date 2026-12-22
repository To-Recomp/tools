cmake_minimum_required(VERSION 3.20)
project(arm11 VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_library(arm11 STATIC
  src/source.cpp src/sha256.cpp src/lzback.cpp src/container.cpp
  src/arm.cpp src/thumb.cpp src/disasm.cpp src/analysis.cpp src/gen.cpp)
target_include_directories(arm11 PUBLIC include)
target_include_directories(arm11 PRIVATE src)
if(MSVC)
  target_compile_options(arm11 PRIVATE /W4)
else()
  target_compile_options(arm11 PRIVATE -Wall -Wextra)
endif()

add_executable(arm11-analyze src/main.cpp)
target_link_libraries(arm11-analyze PRIVATE arm11)
add_executable(arm11-gen src/gen_main.cpp)
target_link_libraries(arm11-gen PRIVATE arm11)

# Runtime of the generated code (CPU state, memory map, dispatcher, instruction semantics) and the 3ds-run host (SVCs, process setup).
# The 3ds-run executable itself is built by the CMake project arm11-gen writes next to the generated sources.
find_package(Threads REQUIRED)
add_library(arm11rt STATIC runtime/memory.cpp runtime/runtime.cpp)
target_include_directories(arm11rt PUBLIC include)
target_link_libraries(arm11rt PUBLIC Threads::Threads)
# SDL3: the window and audio of 3ds-run and the OpenGL host GPU backend of ctrhle.
option(ARM11_SDL "Build the 3ds-run window, audio sink and OpenGL GPU backend with SDL3 when found" ON)
if(ARM11_SDL)
  find_package(SDL3 CONFIG QUIET)
endif()
# The 3DS system services (srv:, APT, fs:USER, gsp::Gpu ...) behind an interface that does not know the runtime: see hle/.
add_library(ctrhle STATIC
  hle/src/hle.cpp hle/src/srv.cpp hle/src/apt.cpp hle/src/errf.cpp hle/src/fs.cpp hle/src/save_archive.cpp hle/src/hid.cpp hle/src/input.cpp hle/src/gsp.cpp hle/src/misc.cpp hle/src/dsp.cpp hle/src/dsp_model.cpp hle/src/aac.cpp hle/src/aac_tables.cpp hle/src/y2r.cpp hle/src/y2r_convert.cpp hle/src/pica_shader.cpp hle/src/pica_blit.cpp hle/src/pica_gpu.cpp hle/src/pica_vertex.cpp hle/src/pica_glsl.cpp hle/src/pica_shadow.cpp hle/src/pica_texture.cpp hle/src/png.cpp)
target_include_directories(ctrhle PUBLIC hle/include)
target_include_directories(ctrhle PRIVATE hle/src)
target_link_libraries(ctrhle PUBLIC arm11 Threads::Threads)
# The host GPU backend (ADR 0006): OpenGL 3.3 core through SDL3.
if(ARM11_SDL AND TARGET SDL3::SDL3)
  target_sources(ctrhle PRIVATE hle/src/pica_gl.cpp)
  target_link_libraries(ctrhle PUBLIC SDL3::SDL3)
  target_compile_definitions(ctrhle PUBLIC CTRHLE_HAVE_GL=1)
endif()
add_library(arm11host STATIC host/src/host.cpp host/src/kernel.cpp host/src/svc_names.cpp host/src/frontend.cpp host/src/audio.cpp)
target_include_directories(arm11host PUBLIC host/include)
target_link_libraries(arm11host PUBLIC ctrhle arm11rt arm11)
# The window of `3ds-run --window` (keyboard, game controller, mouse): SDL3, when it is installed.
if(ARM11_SDL AND TARGET SDL3::SDL3)
  target_sources(arm11host PRIVATE host/src/window.cpp host/src/audio_sdl.cpp)
  target_link_libraries(arm11host PUBLIC SDL3::SDL3)
  target_compile_definitions(arm11host PUBLIC ARM11_HAVE_SDL=1)
endif()
if(NOT MSVC)
  target_compile_options(arm11rt PRIVATE -Wall -Wextra)
  target_compile_options(arm11host PRIVATE -Wall -Wextra)
  target_compile_options(ctrhle PRIVATE -Wall -Wextra)
endif()

option(ARM11_BUILD_TESTS "Build the tests (synthetic images only)" ON)
if(ARM11_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
