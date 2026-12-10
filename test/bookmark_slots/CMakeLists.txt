add_executable(BookmarkSlotsTest BookmarkSlotsTest.cpp ${REPO_ROOT}/src/util/BookmarkSlots.cpp
  ${REPO_ROOT}/src/util/BookmarkUtil.cpp ${REPO_ROOT}/lib/Utf8/Utf8.cpp)
target_include_directories(BookmarkSlotsTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stubs ${REPO_ROOT}/src/util
  ${REPO_ROOT}/lib/Memory ${REPO_ROOT}/lib/Utf8 ${REPO_ROOT}/test/sync_extensions/stubs)
target_link_libraries(BookmarkSlotsTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(BookmarkSlotsTest)

# Bookmark serialization is part of the firmware's already-pinned ArduinoJson
# dependency. Reuse PlatformIO's copy when present; otherwise fetch that same
# revision for standalone host builds.
set(BOOKMARK_JSON_INCLUDE "${REPO_ROOT}/.pio/libdeps/simulator_picco/ArduinoJson/src")
if(NOT EXISTS "${BOOKMARK_JSON_INCLUDE}/ArduinoJson.h")
  FetchContent_Declare(arduinojson
    GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git
    GIT_TAG 733bc4ee82630c88c0a619a883cd3a206efae977)
  FetchContent_MakeAvailable(arduinojson)
  set(BOOKMARK_JSON_INCLUDE "${arduinojson_SOURCE_DIR}/src")
endif()
add_executable(BookmarkJsonTest BookmarkJsonTest.cpp ${REPO_ROOT}/src/util/BookmarkUtil.cpp ${REPO_ROOT}/lib/Utf8/Utf8.cpp)
target_include_directories(BookmarkJsonTest PRIVATE ${BOOKMARK_JSON_INCLUDE} ${REPO_ROOT}/src ${REPO_ROOT}/src/util ${REPO_ROOT}/lib/Utf8 ${REPO_ROOT}/test/sync_extensions/stubs)
target_link_libraries(BookmarkJsonTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(BookmarkJsonTest)
