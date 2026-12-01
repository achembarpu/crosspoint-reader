add_executable(LyraHomeTest
  LyraHomeTest.cpp
  ${REPO_ROOT}/src/util/BookProgress.cpp
)
target_include_directories(LyraHomeTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src/util
  ${REPO_ROOT}/src/components/themes/lyra
)
target_link_libraries(LyraHomeTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(LyraHomeTest)
