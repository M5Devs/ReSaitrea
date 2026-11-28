include(FetchContent)

# IXWebSocket still declares cmake_minimum_required(VERSION 3.4.1), which CMake 4
# refuses to configure; raise the floor for third-party projects only.
if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
  set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "Policy floor for legacy subprojects" FORCE)
endif()

option(RESAITREA_WEBSOCKET_TLS "Build the tunnel with TLS so wss:// works" ON)

# Backend selection:
#   desktop -> OpenSSL from the system (or mbedTLS when the backend is forced)
#   Android -> mbedTLS, fetched and cross-compiled, because the NDK ships no TLS
#              library. A prebuilt OpenSSL tree still wins when the caller sets
#              RESAITREA_ANDROID_OPENSSL_DIR.
set(RESAITREA_WEBSOCKET_TLS_BACKEND "auto" CACHE STRING
    "TLS backend for the tunnel: auto, openssl, mbedtls or none")
set_property(CACHE RESAITREA_WEBSOCKET_TLS_BACKEND PROPERTY STRINGS
             auto openssl mbedtls none)

set(_rs_ws_tls OFF)
set(_rs_ws_backend "none")

if(RESAITREA_WEBSOCKET_TLS AND NOT RESAITREA_WEBSOCKET_TLS_BACKEND STREQUAL "none")
  if(RESAITREA_WEBSOCKET_TLS_BACKEND STREQUAL "mbedtls")
    set(_rs_ws_backend "mbedtls")
  elseif(RESAITREA_WEBSOCKET_TLS_BACKEND STREQUAL "openssl")
    set(_rs_ws_backend "openssl")
  elseif(ANDROID)
    if(RESAITREA_ANDROID_OPENSSL_DIR)
      list(APPEND CMAKE_PREFIX_PATH "${RESAITREA_ANDROID_OPENSSL_DIR}")
      find_package(OpenSSL QUIET)
      if(OPENSSL_FOUND)
        set(_rs_ws_backend "openssl")
      endif()
    endif()
    if(_rs_ws_backend STREQUAL "none")
      set(_rs_ws_backend "mbedtls")
    endif()
  else()
    set(_rs_ws_backend "openssl")
  endif()
endif()

if(_rs_ws_backend STREQUAL "mbedtls")
  include(${CMAKE_CURRENT_LIST_DIR}/MbedTLS.cmake)
  set(USE_MBED_TLS ON CACHE BOOL "" FORCE)
  set(USE_OPEN_SSL OFF CACHE BOOL "" FORCE)
  set(_rs_ws_tls ON)
elseif(_rs_ws_backend STREQUAL "openssl")
  if(NOT OPENSSL_FOUND)
    find_package(OpenSSL REQUIRED)
  endif()
  set(USE_OPEN_SSL ON CACHE BOOL "" FORCE)
  set(_rs_ws_tls ON)
endif()

if(NOT _rs_ws_tls)
  message(STATUS "ReSaitrea: WebSocket built without TLS (ws:// only)")
endif()

# The NDK has no zlib headers in the CMake package config and we do not use
# permessage-deflate on the tunnel; async DNS is unnecessary on Android.
if(ANDROID)
  set(USE_ZLIB OFF CACHE BOOL "" FORCE)
  set(USE_ASYNC_DNS OFF CACHE BOOL "" FORCE)
else()
  set(USE_ZLIB ON CACHE BOOL "" FORCE)
  set(USE_ASYNC_DNS ON CACHE BOOL "" FORCE)
endif()

set(USE_TLS ${_rs_ws_tls} CACHE BOOL "" FORCE)
set(BUILD_DEMO OFF CACHE BOOL "" FORCE)
set(IXWEBSOCKET_INSTALL OFF CACHE BOOL "" FORCE)
set(IXWEBSOCKET_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
  ixwebsocket
  GIT_REPOSITORY https://github.com/machinezone/IXWebSocket.git
  GIT_TAG v13.0.0
  GIT_SHALLOW TRUE
  GIT_PROGRESS TRUE
)

FetchContent_MakeAvailable(ixwebsocket)

if(_rs_ws_backend STREQUAL "mbedtls")
  # IXWebSocket only defines this when it runs find_package(MbedTLS) itself; we
  # hand it MBEDTLS_FOUND, so the 3.x API switch has to be added here. Without
  # it IXSocketMbedTLS.cpp compiles against the mbedTLS 2.x API and fails.
  target_compile_definitions(ixwebsocket
    PUBLIC IXWEBSOCKET_USE_TLS
    PRIVATE IXWEBSOCKET_USE_MBED_TLS_MIN_VERSION_3)
  target_link_libraries(ixwebsocket PUBLIC mbedtls mbedx509 mbedcrypto)
endif()

set(RESAITREA_WEBSOCKET_TLS_ENABLED ${_rs_ws_tls} CACHE INTERNAL "TLS backend active")
set(RESAITREA_WEBSOCKET_TLS_BACKEND_USED ${_rs_ws_backend} CACHE INTERNAL "TLS backend in use")
message(STATUS "ReSaitrea: WebSocket TLS backend: ${_rs_ws_backend}")
