add_executable(CssParserTest
  CssParserTest.cpp
  ${REPO_ROOT}/lib/Epub/Epub/parsers/PublisherFontPrepass.cpp
  ${REPO_ROOT}/lib/Epub/Epub/css/CssParser.cpp
  ${REPO_ROOT}/lib/Epub/Epub/css/CssCacheTransaction.cpp
)

target_include_directories(CssParserTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/lib/Epub/Epub/css
  ${REPO_ROOT}/lib/Epub/Epub/parsers
  ${REPO_ROOT}/lib/AsciiText
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/lib/Memory
)

target_link_libraries(CssParserTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
  expat
)

gtest_discover_tests(CssParserTest)

add_executable(CssParserOomTest CssParserOomTest.cpp ${REPO_ROOT}/lib/Epub/Epub/css/CssParser.cpp
  ${REPO_ROOT}/lib/Epub/Epub/css/CssCacheTransaction.cpp
  ${REPO_ROOT}/lib/Epub/Epub/parsers/PublisherFontPrepass.cpp)
target_include_directories(CssParserOomTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs ${REPO_ROOT}/lib/Epub/Epub ${REPO_ROOT}/lib/Epub/Epub/css ${REPO_ROOT}/lib/AsciiText
  ${REPO_ROOT}/lib/Serialization ${REPO_ROOT}/lib/Memory ${REPO_ROOT}/lib/Epub/Epub/parsers)
target_link_libraries(CssParserOomTest PRIVATE crosspoint_test_common GTest::gtest_main expat)
gtest_discover_tests(CssParserOomTest)

add_executable(PublisherFontTableTest PublisherFontTableTest.cpp)
target_include_directories(PublisherFontTableTest PRIVATE ${REPO_ROOT}/lib/Epub/Epub ${REPO_ROOT}/lib/Epub/Epub/css)
target_link_libraries(PublisherFontTableTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(PublisherFontTableTest)
