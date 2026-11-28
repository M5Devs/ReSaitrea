include(FetchContent)

# IXWebSocket still declares cmake_minimum_required(VERSION 3.4.1), which CMake 4
# refuses to configure; raise the floor for third-party projects only.
if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
  set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "Policy floor for legacy subprojects" FORCE)
endif()

# TLS needs OpenSSL built for the target. On Android that means an ABI-matched
# prebuilt tree, so it is opt-in: without it `ws://` works and the sink rejects
# `wss://` with an explicit error instead of failing at the handshake.
if(ANDROID)
  set(_rs_ws_tls OFF)
  if(RESAITREA_ANDROID_OPENSSL_DIR)
    list(APPEND CMAKE_PREFIX_PATH "${RESAITREA_ANDROID_OPENSSL_DIR}")
    find_package(OpenSSL QUIET)
    if(OPENSSL_FOUND)
      set(_rs_ws_tls ON)
    else()
      message(STATUS "ReSaitrea: RESAITREA_ANDROID_OPENSSL_DIR set but OpenSSL "
                     "not found, building without TLS (ws:// only)")
    endif()
  else()
    message(STATUS "ReSaitrea: Android build without TLS (ws:// only); set "
                   "RESAITREA_ANDROID_OPENSSL_DIR to enable wss://")
  endif()
  # The NDK has no zlib headers in the CMake package config and we do not use
  # permessage-deflate on the tunnel; async DNS is unnecessary for Android.
  set(USE_ZLIB OFF CACHE BOOL "" FORCE)
  set(USE_ASYNC_DNS OFF CACHE BOOL "" FORCE)
else()
  set(_rs_ws_tls ON)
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
