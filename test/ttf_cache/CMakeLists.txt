add_executable(TtfCacheTest
  TtfCacheTest.cpp
  ${REPO_ROOT}/lib/EpdFont/TtfEpdFont.cpp
  ${REPO_ROOT}/lib/EpdFont/ComplexShaper.cpp
  ${REPO_ROOT}/lib/EpdFont/ShapedFontIdentity.cpp
  ${REPO_ROOT}/lib/EpdFont/ShapedFontManifest.cpp
  ${OT_SHAPER_SOURCES}
  ${REPO_ROOT}/lib/EpdFont/EpdFont.cpp
  ${REPO_ROOT}/lib/EpdFont/EpdFontFamily.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)
target_include_directories(TtfCacheTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/test/complex_shaper/stubs
  ${OT_SHAPER_INCLUDE_DIR}
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/freeink-sdk/libs/font/FreeInkFont/include
)
target_compile_definitions(TtfCacheTest PRIVATE BOARD_HAS_PSRAM=1 SIMULATOR=1
  SHAPING_FIXTURE_DIR="${REPO_ROOT}/test/complex_shaper/data")
target_link_libraries(TtfCacheTest PRIVATE crosspoint_test_common GTest::gtest_main)
if(NOT APPLE)
  find_package(OpenSSL REQUIRED)
  target_link_libraries(TtfCacheTest PRIVATE OpenSSL::Crypto)
endif()
gtest_discover_tests(TtfCacheTest)
