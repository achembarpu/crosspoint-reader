include(FetchContent)
FetchContent_Declare(arduinojson
  GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git
  GIT_TAG v7.4.2
  SOURCE_SUBDIR no-build
)
FetchContent_MakeAvailable(arduinojson)

add_executable(PluginWebTest
  PluginWebTest.cpp
  ${REPO_ROOT}/src/util/PluginLocations.cpp
)
target_include_directories(PluginWebTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src/util
  ${REPO_ROOT}/src/network
  ${REPO_ROOT}/lib/Memory
)
target_include_directories(PluginWebTest SYSTEM PRIVATE ${arduinojson_SOURCE_DIR}/src)
target_link_libraries(PluginWebTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(PluginWebTest)
