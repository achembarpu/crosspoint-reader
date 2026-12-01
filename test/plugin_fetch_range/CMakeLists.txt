add_executable(PluginFetchRangeTest PluginFetchRangeTest.cpp)
target_include_directories(PluginFetchRangeTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/freeink-sdk/libs/network/SecureNet/test/host/stubs
  ${REPO_ROOT}/freeink-sdk/libs/network/SecureNet/include
  ${REPO_ROOT}/src/network
)
target_link_libraries(PluginFetchRangeTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(PluginFetchRangeTest)
