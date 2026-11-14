add_executable(BookOwnerRegistryTest
  BookOwnerRegistryTest.cpp
  ${REPO_ROOT}/src/util/BookOwnerRegistry.cpp
  ${REPO_ROOT}/src/util/BookOwnerAccess.cpp
  ${REPO_ROOT}/src/util/BookmarkUtil.cpp
)
target_include_directories(BookOwnerRegistryTest PRIVATE
  ${REPO_ROOT}/test/transfer_replace/stubs
  ${REPO_ROOT}/test/book_move/stubs
  ${REPO_ROOT}/src
  ${REPO_ROOT}/src/util
  ${REPO_ROOT}/lib/Memory
)
target_link_libraries(BookOwnerRegistryTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(BookOwnerRegistryTest)
