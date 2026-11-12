add_executable(SectionCacheTest SectionCacheTest.cpp)
target_include_directories(SectionCacheTest PRIVATE ${REPO_ROOT}/lib/Epub/Epub)
target_link_libraries(SectionCacheTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(SectionCacheTest)
