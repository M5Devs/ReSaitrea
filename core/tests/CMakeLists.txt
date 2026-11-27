add_executable(resaitrea_tests
  test_encoded_packet.cpp
  test_adaptive_scheduler.cpp
  test_packet_hub.cpp
  test_thread_safety.cpp
  test_c_api.cpp
)

target_link_libraries(resaitrea_tests PRIVATE resaitrea::core GTest::gtest_main)

if(MSVC)
  target_compile_options(resaitrea_tests PRIVATE /W4)
else()
  target_compile_options(resaitrea_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(GoogleTest)
gtest_discover_tests(resaitrea_tests DISCOVERY_TIMEOUT 60)
