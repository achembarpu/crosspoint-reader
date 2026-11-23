add_executable(ProgressFileTest ProgressFileTest.cpp ${REPO_ROOT}/src/activities/reader/ProgressFile.cpp)
target_include_directories(ProgressFileTest PRIVATE stubs ${REPO_ROOT}/src/activities/reader)
target_link_libraries(ProgressFileTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(ProgressFileTest)
