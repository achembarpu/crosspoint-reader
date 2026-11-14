add_executable(PageRasterCacheTest CacheTest.cpp)
target_include_directories(PageRasterCacheTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src/activities/reader)
add_test(NAME PageRasterCacheTest COMMAND PageRasterCacheTest)
