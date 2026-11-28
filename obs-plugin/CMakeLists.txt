# ReSaitrea OBS Studio plugin (Milestone 3B).
#
# Three targets keep the OBS dependency at the edge:
#   resaitrea_obs_core  config / packet mapping / pipeline / registry (no OBS, no Qt)
#   resaitrea_obs_ui    the Qt6 dock (Qt only)
#   resaitrea-obs       the loadable module: obs_output_info + plugin-main (libobs)

find_package(PkgConfig QUIET)

set(_obs_ok FALSE)
if(PkgConfig_FOUND)
  pkg_check_modules(OBS QUIET IMPORTED_TARGET libobs)
endif()

if(NOT OBS_FOUND)
  message(STATUS "ReSaitrea: libobs not found, skipping the OBS plugin")
  return()
endif()

find_package(Qt6 QUIET COMPONENTS Core Widgets)
if(NOT Qt6_FOUND)
  message(STATUS "ReSaitrea: Qt6 Widgets not found, skipping the OBS plugin")
  return()
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
# Static helpers end up inside the loadable module, so they must be PIC.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

include(${PROJECT_SOURCE_DIR}/core/cmake/JSON.cmake)

add_library(resaitrea_obs_core STATIC
  src/rs_config.cpp
  src/rs_packet_map.cpp
  src/rs_pipeline.cpp
  src/rs_registry.cpp
)
target_include_directories(resaitrea_obs_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(resaitrea_obs_core
  PUBLIC resaitrea::core
  PRIVATE nlohmann_json::nlohmann_json
)
set_target_properties(resaitrea_obs_core PROPERTIES CXX_EXTENSIONS OFF)

add_library(resaitrea_obs_ui STATIC src/rs_dock.cpp)
target_include_directories(resaitrea_obs_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(resaitrea_obs_ui
  PUBLIC resaitrea_obs_core Qt6::Core Qt6::Widgets
)
set_target_properties(resaitrea_obs_ui PROPERTIES
  AUTOMOC ON
  CXX_EXTENSIONS OFF
)

# The OBS glue (obs_output_info + encoder_packet mapping) as a static library so
# both the loadable module and the live test link the exact same code.
add_library(resaitrea_obs_output STATIC src/rs_output.cpp)
target_include_directories(resaitrea_obs_output PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(resaitrea_obs_output
  PUBLIC resaitrea_obs_core
  PRIVATE PkgConfig::OBS
)

# The loadable plugin. libobs plugins are plain shared objects without the
# "lib" prefix, loaded by OBS from obs-plugins/<arch>/.
add_library(resaitrea-obs MODULE src/plugin-main.cpp)
set_target_properties(resaitrea-obs PROPERTIES
  PREFIX ""
  CXX_EXTENSIONS OFF
)
target_link_libraries(resaitrea-obs PRIVATE
  resaitrea_obs_output
  resaitrea_obs_ui
  PkgConfig::OBS
)

find_library(OBS_FRONTEND_LIB NAMES obs-frontend-api)
if(OBS_FRONTEND_LIB)
  target_link_libraries(resaitrea-obs PRIVATE ${OBS_FRONTEND_LIB})
else()
  message(WARNING "ReSaitrea: libobs-frontend-api not found, the dock will be disabled")
endif()

# Distribution layout (Debian/Ubuntu): modules in <libdir>/obs-plugins, data in
# <datadir>/obs/obs-plugins/<name>. The per-user layout OBS reads from
# ~/.config/obs-studio/plugins/<name>/bin/64bit is documented in README.md.
include(GNUInstallDirs)
install(TARGETS resaitrea-obs
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/obs-plugins
)
install(DIRECTORY data/locale
  DESTINATION ${CMAKE_INSTALL_DATADIR}/obs/obs-plugins/resaitrea-obs
)

if(BUILD_TESTING)
  include(${PROJECT_SOURCE_DIR}/core/cmake/GoogleTest.cmake)
  add_subdirectory(tests)
endif()
