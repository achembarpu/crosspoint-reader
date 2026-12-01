add_executable(PublisherFontPathTest PublisherFontPathTest.cpp)
target_include_directories(PublisherFontPathTest PRIVATE ${REPO_ROOT}/lib/Epub/Epub ${REPO_ROOT}/lib/Epub/Epub/css)
target_link_libraries(PublisherFontPathTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(PublisherFontPathTest)
