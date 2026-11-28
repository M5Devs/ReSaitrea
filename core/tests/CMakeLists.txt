add_executable(resaitrea_tests
  test_encoded_packet.cpp
  test_adaptive_scheduler.cpp
  test_packet_hub.cpp
  test_thread_safety.cpp
  test_c_api.cpp
  test_wire.cpp
  test_redact.cpp
)

if(RESAITREA_ENABLE_WEBSOCKET)
  list(APPEND RESAITREA_TESTS_EXTRA
    test_websocket_loopback.cpp
    test_websocket_tls.cpp
    test_c_api_tunnel.cpp
  )
endif()

if(RESAITREA_RCLONE_ENABLED)
  list(APPEND RESAITREA_TESTS_EXTRA test_rclone_bridge.cpp)
endif()
if(FFMPEG_FOUND)
  list(APPEND RESAITREA_TESTS_EXTRA test_ffmpeg_mux.cpp)
endif()
if(SRT_FOUND)
  list(APPEND RESAITREA_TESTS_EXTRA test_srt_loopback.cpp)
endif()

if(RESAITREA_TESTS_EXTRA)
  target_sources(resaitrea_tests PRIVATE ${RESAITREA_TESTS_EXTRA})
endif()

target_link_libraries(resaitrea_tests PRIVATE resaitrea::core GTest::gtest_main)

# Test fixtures (the self-signed TLS pair) live next to the sources.
target_compile_definitions(resaitrea_tests PRIVATE
  RESAITREA_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")

if(RESAITREA_WITH_WEBSOCKET)
  # The loopback tests drive a raw IXWebSocket client and the HTTP health probe.
  target_link_libraries(resaitrea_tests PRIVATE ixwebsocket)
endif()
if(RESAITREA_RCLONE_ENABLED)
  target_link_libraries(resaitrea_tests PRIVATE nlohmann_json::nlohmann_json)
endif()
if(FFMPEG_FOUND)
  target_link_libraries(resaitrea_tests PRIVATE PkgConfig::FFMPEG)
endif()
if(SRT_FOUND)
  target_link_libraries(resaitrea_tests PRIVATE PkgConfig::SRT)
endif()

if(MSVC)
  target_compile_options(resaitrea_tests PRIVATE /W4)
else()
  target_compile_options(resaitrea_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(GoogleTest)
gtest_discover_tests(resaitrea_tests DISCOVERY_TIMEOUT 60)
