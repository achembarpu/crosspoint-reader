add_executable(ProtectedFileReplacementTest
  ProtectedFileReplacementTest.cpp
  ${REPO_ROOT}/src/network/ProtectedFileReplacement.cpp
)

target_include_directories(ProtectedFileReplacementTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src/network
  ${REPO_ROOT}/lib/Memory
)

target_link_libraries(ProtectedFileReplacementTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ProtectedFileReplacementTest)
