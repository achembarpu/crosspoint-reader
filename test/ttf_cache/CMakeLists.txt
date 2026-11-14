add_executable(TtfCacheTest
  TtfCacheTest.cpp
  ${REPO_ROOT}/lib/EpdFont/TtfEpdFont.cpp
  ${REPO_ROOT}/lib/EpdFont/EpdFont.cpp
  ${REPO_ROOT}/lib/EpdFont/EpdFontFamily.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
target_include_directories(TtfCacheTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/freeink-sdk/libs/font/FreeInkFont/include
)
target_compile_definitions(TtfCacheTest PRIVATE BOARD_HAS_PSRAM=1)
target_link_libraries(TtfCacheTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(TtfCacheTest)
