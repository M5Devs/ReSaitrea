option(RESAITREA_WITH_WEBSOCKET "Build the WebSocket tunnel transport (IXWebSocket)" ON)
option(RESAITREA_WITH_FFMPEG "Build the FFmpeg mux transport when FFmpeg is available" ON)
option(RESAITREA_WITH_SRT "Build the SRT transport when libsrt is available" ON)

set(RESAITREA_CORE_SOURCES
  src/encoded_packet.cpp
  src/adaptive_scheduler.cpp
  src/packet_hub.cpp
  src/c_api.cpp
  src/wire.cpp
  src/queued_sink.cpp
)

if(RESAITREA_WITH_WEBSOCKET)
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/IXWebSocket.cmake)
  list(APPEND RESAITREA_CORE_SOURCES
    src/transport/websocket_sink.cpp
    src/transport/websocket_source.cpp
  )
endif()

if(RESAITREA_WITH_FFMPEG)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(FFMPEG QUIET IMPORTED_TARGET
      libavformat libavcodec libavutil)
  endif()
  if(FFMPEG_FOUND)
    list(APPEND RESAITREA_CORE_SOURCES src/transport/ffmpeg_mux_sink.cpp)
  else()
    message(STATUS "ReSaitrea: FFmpeg not found, FFmpegMuxSink disabled")
  endif()
endif()

if(RESAITREA_WITH_SRT)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(SRT QUIET IMPORTED_TARGET srt)
  endif()
  if(SRT_FOUND)
    list(APPEND RESAITREA_CORE_SOURCES src/transport/srt_transport.cpp)
  else()
    message(STATUS "ReSaitrea: libsrt not found, SRT transport disabled")
  endif()
endif()

add_library(resaitrea ${RESAITREA_CORE_SOURCES})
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

if(RESAITREA_WITH_WEBSOCKET)
  target_link_libraries(resaitrea PRIVATE ixwebsocket)
  target_compile_definitions(resaitrea PUBLIC RESAITREA_HAS_WEBSOCKET=1)
endif()

if(FFMPEG_FOUND)
  target_link_libraries(resaitrea PRIVATE PkgConfig::FFMPEG)
  target_compile_definitions(resaitrea PUBLIC RESAITREA_HAS_FFMPEG=1)
endif()

if(SRT_FOUND)
  target_link_libraries(resaitrea PRIVATE PkgConfig::SRT)
  target_compile_definitions(resaitrea PUBLIC RESAITREA_HAS_SRT=1)
endif()

if(BUILD_TESTING)
  enable_testing()
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/GoogleTest.cmake)
  add_subdirectory(tests)
endif()
