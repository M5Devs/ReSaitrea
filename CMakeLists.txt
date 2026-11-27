cmake_minimum_required(VERSION 3.20)
project(ReSaitrea VERSION 0.1.0 LANGUAGES C CXX)

# Core library (libresaitrea) + tests. Relay / OBS plugin / Android targets are
# added by later milestones.
include(CTest)

if(NOT DEFINED CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 20)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_subdirectory(core)
