set(RESAITREA_OBS_TEST_SOURCES
  test_config.cpp
  test_packet_map.cpp
  test_pipeline.cpp
  test_registry.cpp
  test_dock.cpp
)

add_executable(resaitrea_obs_tests ${RESAITREA_OBS_TEST_SOURCES})
target_link_libraries(resaitrea_obs_tests PRIVATE resaitrea_obs_ui GTest::gtest_main)
add_test(NAME resaitrea_obs_tests COMMAND resaitrea_obs_tests)
set_tests_properties(resaitrea_obs_tests PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

# Runs the real libobs glue: registration, obs_data settings, encoder_packet
# fan-out into an MPEG-TS file, plus a dlopen of the built module. libobs needs
# an X display, so these run with Xvfb (via xvfb-run) and skip themselves when
# obs_startup fails.
add_executable(resaitrea_obs_live_tests test_obs_live.cpp)
target_link_libraries(resaitrea_obs_live_tests
  PRIVATE resaitrea_obs_output PkgConfig::OBS GTest::gtest_main ${CMAKE_DL_LIBS}
)

find_program(XVFB_RUN xvfb-run)
if(XVFB_RUN)
  set(RESAITREA_XVFB ${XVFB_RUN} -a)
else()
  message(STATUS "ReSaitrea: xvfb-run not found, the live OBS tests will skip")
  set(RESAITREA_XVFB "")
endif()

add_test(NAME resaitrea_obs_live
         COMMAND ${RESAITREA_XVFB} $<TARGET_FILE:resaitrea_obs_live_tests>
                 --gtest_filter=-ObsLive.ModuleLoadsStandalone)

# Loads the built module with dlopen, the way OBS does, in its own process so the
# output registry starts clean.
add_test(NAME resaitrea_obs_module_load
         COMMAND ${RESAITREA_XVFB} ${CMAKE_COMMAND} -E env
                 RESAITREA_OBS_MODULE=$<TARGET_FILE:resaitrea-obs>
                 $<TARGET_FILE:resaitrea_obs_live_tests>
                 --gtest_filter=ObsLive.ModuleLoadsStandalone)
