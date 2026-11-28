include(FetchContent)

# mbedTLS: the TLS backend for the Android NDK build. It is a plain C library
# with no package-config discovery step, so it cross-compiles for every ABI
# without a prebuilt tree (unlike OpenSSL, which the NDK does not ship).
#
# IXWebSocket picks its backend through cache variables it reads itself
# (`USE_MBED_TLS`, `MBEDTLS_FOUND`, `MBEDTLS_INCLUDE_DIRS`,
# `MBEDTLS_LIBRARIES`), so this file must run *before* IXWebSocket.cmake.

if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
  set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "Policy floor for legacy subprojects" FORCE)
endif()

set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
set(MBEDTLS_INSTALL OFF CACHE BOOL "" FORCE)
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_EXECUTABLE)
  set(MBEDTLS_PYTHON_EXECUTABLE "${Python3_EXECUTABLE}" CACHE STRING "" FORCE)
endif()

FetchContent_Declare(
  mbedtls
  GIT_REPOSITORY https://github.com/Mbed-TLS/mbedtls.git
  GIT_TAG v3.6.2
  GIT_SHALLOW TRUE
  GIT_PROGRESS TRUE
  # mbedTLS 3.6 refuses to configure without `framework/` (it is wired into the
  # top-level CMakeLists even with testing and programs disabled).
  GIT_SUBMODULES "framework"
  GIT_SUBMODULES_RECURSE FALSE
)

FetchContent_MakeAvailable(mbedtls)

# IXWebSocket trusts these instead of calling find_package(MbedTLS), which has
# no package config in a FetchContent tree.
set(MBEDTLS_FOUND TRUE CACHE BOOL "" FORCE)
set(MBEDTLS_INCLUDE_DIRS
    "${mbedtls_SOURCE_DIR}/include"
    CACHE STRING "" FORCE)
set(MBEDTLS_LIBRARIES mbedtls mbedx509 mbedcrypto CACHE STRING "" FORCE)
set(MBEDTLS_VERSION_GREATER_THAN_3 TRUE CACHE BOOL "" FORCE)

message(STATUS "ReSaitrea: mbedTLS ${mbedtls_VERSION} fetched for TLS (wss://)")
