cmake_minimum_required(VERSION 3.24)
project(vita-shaderc VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(VSC_TESTS "Build the tests" ON)
option(VSC_SANITIZE "Build with address and undefined behaviour sanitizers" OFF)
option(VSC_STATIC "Link the command line tools statically" OFF)

# ---- third party: only the GLSL front end and the SPIR-V tools ----
include(FetchContent)
set(FETCHCONTENT_QUIET ON)
set(SPIRV_SKIP_TESTS ON CACHE BOOL "" FORCE)
set(SPIRV_SKIP_EXECUTABLES ON CACHE BOOL "" FORCE)
set(SPIRV_WERROR OFF CACHE BOOL "" FORCE)
set(SPIRV_HEADERS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
set(ENABLE_CTEST OFF CACHE BOOL "" FORCE)
set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(spirv-headers GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Headers.git
  GIT_TAG ce4f29cd5a7b810166292fcf2bb0f7fb9918c60e SYSTEM)
FetchContent_Declare(spirv-tools GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Tools.git
  GIT_TAG 8d1dab26c05c1074957935926f234ebc7f70c0f2 SYSTEM)
FetchContent_Declare(glslang GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git
  GIT_TAG 9ca251cdc6cc97f1e464eae7f2a5bf152ca0bcb6 SYSTEM)
FetchContent_MakeAvailable(spirv-headers spirv-tools glslang)

# ---- compiler ----
file(GLOB_RECURSE VSC_SOURCES CONFIGURE_DEPENDS src/*.cpp)
list(REMOVE_ITEM VSC_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp)
add_library(vita_shaderc STATIC ${VSC_SOURCES})
target_include_directories(vita_shaderc PUBLIC include)
target_link_libraries(vita_shaderc PRIVATE glslang glslang-default-resource-limits SPIRV SPIRV-Tools-opt SPIRV-Tools-static
  PUBLIC SPIRV-Headers::SPIRV-Headers)
target_compile_options(vita_shaderc PRIVATE -Wall -Wextra -Wshadow)
if(VSC_SANITIZE)
  # glslang has no run-time type information, which the vptr check needs.
  target_compile_options(vita_shaderc PUBLIC -fsanitize=address,undefined -fno-sanitize=vptr -fno-omit-frame-pointer)
  target_link_options(vita_shaderc PUBLIC -fsanitize=address,undefined)
endif()

add_executable(vita-shaderc src/main.cpp)
target_link_libraries(vita-shaderc PRIVATE vita_shaderc)
if(VSC_STATIC)
  target_link_options(vita_shaderc PUBLIC -static)
endif()
install(TARGETS vita-shaderc)

if(VSC_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
