include(${CMAKE_CURRENT_SOURCE_DIR}/../core/cmake/JSON.cmake)

# The cloud bridge is part of the relay (flags, ingest thread, /healthz block),
# so a core built without it would fail to link with confusing symbol errors.
if(NOT RESAITREA_ENABLE_RCLONE)
  message(FATAL_ERROR
    "The relay needs the rclone cloud bridge: build with -DRESAITREA_ENABLE_RCLONE=ON")
endif()

add_executable(resaitrea-relay
  main.cpp
  relay_config.cpp
)

target_compile_features(resaitrea-relay PRIVATE cxx_std_20)
set_target_properties(resaitrea-relay PROPERTIES CXX_EXTENSIONS OFF)

target_link_libraries(resaitrea-relay PRIVATE resaitrea::core nlohmann_json::nlohmann_json)

if(MSVC)
  target_compile_options(resaitrea-relay PRIVATE /W4)
else()
  target_compile_options(resaitrea-relay PRIVATE -Wall -Wextra -Wpedantic)
endif()

install(TARGETS resaitrea-relay RUNTIME DESTINATION bin)

if(BUILD_TESTING)
  add_executable(relay_config_tests relay_config_test.cpp relay_config.cpp)
  target_compile_features(relay_config_tests PRIVATE cxx_std_20)
  target_link_libraries(relay_config_tests PRIVATE GTest::gtest_main
                        nlohmann_json::nlohmann_json)
  include(GoogleTest)
  gtest_discover_tests(relay_config_tests DISCOVERY_TIMEOUT 60)
endif()
