set(OPDS_SRC ${REPO_ROOT}/freeink-sdk/libs/network/Opds/src)
add_executable(OpdsClientTest
  OpdsClientTest.cpp
  ${REPO_ROOT}/lib/expat/xmlparse.c
  ${REPO_ROOT}/lib/expat/xmlrole.c
  ${REPO_ROOT}/lib/expat/xmltok.c
  ${OPDS_SRC}/OpdsClient.cpp
  ${OPDS_SRC}/OpdsFeedParser.cpp
  ${OPDS_SRC}/OpdsParser.cpp
  ${OPDS_SRC}/Opds2Parser.cpp
  ${OPDS_SRC}/OpdsAuthDoc.cpp
  ${OPDS_SRC}/OpdsImplicitAuth.cpp
  ${OPDS_SRC}/OpdsSearchTemplate.cpp
  ${OPDS_SRC}/OpdsPublicationDoc.cpp
  ${OPDS_SRC}/OpenSearchDescParser.cpp
  ${REPO_ROOT}/freeink-sdk/libs/network/JsonSax/src/StreamingJsonParser.cpp
)
target_include_directories(OpdsClientTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/lib/expat
  ${REPO_ROOT}/freeink-sdk/libs/network/Opds/include
  ${REPO_ROOT}/freeink-sdk/libs/network/JsonSax/include
)
target_compile_definitions(OpdsClientTest PRIVATE XML_CONTEXT_BYTES=0 XML_GE=0)
target_link_libraries(OpdsClientTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(OpdsClientTest)
