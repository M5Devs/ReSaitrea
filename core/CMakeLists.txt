add_library(resaitrea
  src/encoded_packet.cpp
  src/adaptive_scheduler.cpp
  src/packet_hub.cpp
  src/c_api.cpp
)
add_library(resaitrea::core ALIAS resaitrea)

target_compile_features(resaitrea PUBLIC cxx_std_20)
set_target_properties(resaitrea PROPERTIES
  CXX_EXTENSIONS OFF
  POSITION_INDEPENDENT_CODE ON
)
target_include_directories(resaitrea
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_definitions(resaitrea PRIVATE RESAITREA_CORE_EXPORTS)

find_package(Threads REQUIRED)
target_link_libraries(resaitrea PUBLIC Threads::Threads)

if(BUILD_TESTING)
  enable_testing()
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/GoogleTest.cmake)
  add_subdirectory(tests)
endif()
