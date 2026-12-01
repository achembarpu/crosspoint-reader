add_executable(PublisherFontBytesTest PublisherFontBytesTest.cpp)
target_include_directories(PublisherFontBytesTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/lib/Epub/Epub ${REPO_ROOT}/lib/hal)
target_link_libraries(PublisherFontBytesTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(PublisherFontBytesTest)
