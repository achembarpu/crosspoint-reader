add_executable(LcpInstallJournalTest
  LcpInstallJournalTest.cpp
  ${REPO_ROOT}/src/network/LcpInstallJournal.cpp
  ${REPO_ROOT}/src/network/ProtectedFileReplacement.cpp
)
target_include_directories(LcpInstallJournalTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/transfer_replace/stubs
  ${REPO_ROOT}/src/network
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/Memory
)
target_link_libraries(LcpInstallJournalTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(LcpInstallJournalTest)
