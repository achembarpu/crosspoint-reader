add_executable(ShapedFontIdentityTest
  ShapedFontIdentityTest.cpp
  ${REPO_ROOT}/lib/EpdFont/ShapedFontIdentity.cpp
  ${REPO_ROOT}/lib/EpdFont/ShapedFontManifest.cpp
)
target_include_directories(ShapedFontIdentityTest PRIVATE ${REPO_ROOT}/lib/EpdFont ${REPO_ROOT}/lib/Epub/Epub)
target_compile_definitions(ShapedFontIdentityTest PRIVATE SIMULATOR=1)
target_link_libraries(ShapedFontIdentityTest PRIVATE crosspoint_test_common GTest::gtest_main)
if(NOT APPLE)
  find_package(OpenSSL REQUIRED)
  target_link_libraries(ShapedFontIdentityTest PRIVATE OpenSSL::Crypto)
endif()
gtest_discover_tests(ShapedFontIdentityTest)
