cmake_minimum_required(VERSION 3.22)
project(resaitrea_jni LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# app/src/main/cpp -> repository root (five levels up).
get_filename_component(RESAITREA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)

# Host-only pieces (GoogleTest, the relay daemon, the OBS plugin) must not be
# part of the app build.
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(RESAITREA_ENABLE_FFMPEG OFF CACHE BOOL "" FORCE)
set(RESAITREA_ENABLE_SRT OFF CACHE BOOL "" FORCE)

add_subdirectory("${RESAITREA_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/resaitrea")

add_library(resaitrea_jni SHARED rs_jni.cpp)
target_link_libraries(resaitrea_jni PRIVATE resaitrea log)
target_compile_options(resaitrea_jni PRIVATE -Wall -Wextra -Wno-unused-parameter)
