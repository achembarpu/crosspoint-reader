add_executable(BookMoveTest BookMoveTest.cpp ${REPO_ROOT}/src/network/ProtectedBookMove.cpp)
target_include_directories(BookMoveTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stubs ${REPO_ROOT}/test/transfer_replace/stubs ${REPO_ROOT}/src/network ${REPO_ROOT}/src ${REPO_ROOT}/lib/Memory)
target_link_libraries(BookMoveTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(BookMoveTest)
