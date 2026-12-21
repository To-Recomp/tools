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
  src/arm.cpp src/thumb.cpp src/disasm.cpp src/analysis.cpp)
target_include_directories(arm11 PUBLIC include)
target_include_directories(arm11 PRIVATE src)
if(MSVC)
  target_compile_options(arm11 PRIVATE /W4)
else()
  target_compile_options(arm11 PRIVATE -Wall -Wextra)
endif()

add_executable(arm11-analyze src/main.cpp)
target_link_libraries(arm11-analyze PRIVATE arm11)

option(ARM11_BUILD_TESTS "Build the tests (synthetic images only)" ON)
if(ARM11_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
