add_executable(WifiConnectionTest WifiConnectionTest.cpp)
target_include_directories(WifiConnectionTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${REPO_ROOT}/src/network)
target_link_libraries(WifiConnectionTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(WifiConnectionTest)
