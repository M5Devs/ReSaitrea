#
# libresaitrea. Builds on desktop (Linux/macOS) and on Android through the NDK
# toolchain file; the Android app passes -DRESAITREA_ENABLE_FFMPEG=OFF
# -DRESAITREA_ENABLE_SRT=OFF and still gets PacketHub, AdaptiveScheduler,
# RSWire, WebSocketSink and the C ABI without any host dependency.
#

# On Android FFmpeg and SRT are opt-in: both need ABI-specific prebuilt
# libraries and neither is used by the app (recording goes through MediaMuxer).
if(ANDROID)
  set(_rs_ffmpeg_default OFF)
  set(_rs_srt_default OFF)
  # rclone is a desktop daemon feature: it fork/execs a binary the app cannot ship.
  set(_rs_rclone_default OFF)
else()
  set(_rs_ffmpeg_default ON)
  set(_rs_srt_default ON)
  set(_rs_rclone_default ON)
endif()

option(RESAITREA_ENABLE_WEBSOCKET "Build the WebSocket tunnel transport (IXWebSocket)" ON)
option(RESAITREA_ENABLE_RCLONE
       "Build the rclone cloud bridge (POSIX process + HTTP controller)" ${_rs_rclone_default})
option(RESAITREA_ENABLE_FFMPEG "Build the FFmpeg mux transport when FFmpeg is available" ${_rs_ffmpeg_default})
option(RESAITREA_ENABLE_SRT "Build the SRT transport when libsrt is available" ${_rs_srt_default})

# Legacy spellings, so existing build scripts keep working.
foreach(_feature WEBSOCKET FFMPEG SRT)
  if(DEFINED RESAITREA_WITH_${_feature})
    message(STATUS "ReSaitrea: RESAITREA_WITH_${_feature} is deprecated, "
                   "use RESAITREA_ENABLE_${_feature}")
    set(RESAITREA_ENABLE_${_feature} ${RESAITREA_WITH_${_feature}} CACHE BOOL "" FORCE)
    # Drop the migrated entry so the warning is printed once per build tree.
    unset(RESAITREA_WITH_${_feature} CACHE)
  endif()
  set(RESAITREA_WITH_${_feature} ${RESAITREA_ENABLE_${_feature}})
endforeach()

set(RESAITREA_CORE_SOURCES
  src/encoded_packet.cpp
  src/adaptive_scheduler.cpp
  src/packet_hub.cpp
  src/c_api.cpp
  src/wire.cpp
  src/queued_sink.cpp
  src/redact.cpp
)

if(RESAITREA_ENABLE_WEBSOCKET)
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/IXWebSocket.cmake)
  list(APPEND RESAITREA_CORE_SOURCES
    src/transport/websocket_sink.cpp
    src/transport/websocket_source.cpp
  )
endif()

if(RESAITREA_ENABLE_RCLONE AND NOT ANDROID)
  list(APPEND RESAITREA_CORE_SOURCES src/transport/rclone_bridge.cpp)
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/JSON.cmake)
  set(RESAITREA_RCLONE_ENABLED ON)
else()
  set(RESAITREA_RCLONE_ENABLED OFF)
endif()

if(RESAITREA_ENABLE_FFMPEG)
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

if(RESAITREA_ENABLE_SRT)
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

if(RESAITREA_ENABLE_WEBSOCKET)
  target_link_libraries(resaitrea PRIVATE ixwebsocket)
  target_compile_definitions(resaitrea PUBLIC RESAITREA_HAS_WEBSOCKET=1)
  if(RESAITREA_WEBSOCKET_TLS_ENABLED)
    # Consumed by websocket_transport.h and by the C ABI capability query.
    target_compile_definitions(resaitrea PUBLIC RESAITREA_HAS_WEBSOCKET_TLS=1)
  endif()
endif()

if(RESAITREA_RCLONE_ENABLED)
  target_link_libraries(resaitrea PRIVATE nlohmann_json::nlohmann_json)
  target_compile_definitions(resaitrea PUBLIC RESAITREA_HAS_RCLONE=1)
endif()

if(FFMPEG_FOUND)
  target_link_libraries(resaitrea PRIVATE PkgConfig::FFMPEG)
  target_compile_definitions(resaitrea PUBLIC RESAITREA_HAS_FFMPEG=1)
endif()

if(SRT_FOUND)
  target_link_libraries(resaitrea PRIVATE PkgConfig::SRT)
  target_compile_definitions(resaitrea PUBLIC RESAITREA_HAS_SRT=1)
endif()

if(ANDROID)
  target_compile_definitions(resaitrea PUBLIC RESAITREA_PLATFORM_ANDROID=1)
endif()

# Host-only: GoogleTest and a desktop process model.
if(BUILD_TESTING AND NOT ANDROID)
  enable_testing()
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/GoogleTest.cmake)
  add_subdirectory(tests)
endif()
