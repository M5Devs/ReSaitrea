cmake_minimum_required(VERSION 3.20)
project(ReSaitrea VERSION 0.1.0 LANGUAGES C CXX)

# Core library (libresaitrea) + tests, the headless relay and the OBS plugin.
# The Android target is added by a later milestone.
include(CTest)

if(NOT DEFINED CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 20)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(RESAITREA_BUILD_RELAY "Build the headless relay daemon" ON)
option(RESAITREA_BUILD_OBS_PLUGIN "Build the OBS Studio plugin when libobs and Qt6 are present" ON)

add_subdirectory(core)

# Android builds only the core: the app supplies its own JNI layer and the
# relay daemon / OBS plugin are desktop targets.
if(ANDROID)
  return()
endif()

if(RESAITREA_BUILD_RELAY AND RESAITREA_ENABLE_WEBSOCKET)
  add_subdirectory(relay)
elseif(RESAITREA_BUILD_RELAY)
  message(STATUS "ReSaitrea: relay needs the WebSocket transport, skipping")
endif()

if(RESAITREA_BUILD_OBS_PLUGIN)
  add_subdirectory(obs-plugin)
endif()
