add_executable(ProtectedFileReplacementTest
  ProtectedFileReplacementTest.cpp
  ${REPO_ROOT}/src/network/ProtectedFileReplacement.cpp
)

target_include_directories(ProtectedFileReplacementTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src/network
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/Memory
)

target_link_libraries(ProtectedFileReplacementTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ProtectedFileReplacementTest)

add_executable(HttpDownloaderSafetyTest HttpDownloaderSafetyTest.cpp
  ${REPO_ROOT}/src/network/HttpDownloader.cpp
  ${REPO_ROOT}/src/network/ProtectedFileReplacement.cpp)
target_include_directories(HttpDownloaderSafetyTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs ${REPO_ROOT}/src/network ${REPO_ROOT}/src ${REPO_ROOT}/lib/Memory)
target_compile_definitions(HttpDownloaderSafetyTest PRIVATE CROSSPOINT_VERSION="test")
target_link_libraries(HttpDownloaderSafetyTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(HttpDownloaderSafetyTest)

add_executable(OpdsCoverStageTest OpdsCoverStageTest.cpp
  ${REPO_ROOT}/src/network/HttpDownloader.cpp
  ${REPO_ROOT}/src/network/ProtectedFileReplacement.cpp)
target_include_directories(OpdsCoverStageTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs ${REPO_ROOT}/src ${REPO_ROOT}/src/network ${REPO_ROOT}/lib/Memory)
target_compile_definitions(OpdsCoverStageTest PRIVATE CROSSPOINT_VERSION="test")
target_link_libraries(OpdsCoverStageTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(OpdsCoverStageTest)
