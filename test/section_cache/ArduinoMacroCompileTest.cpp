#include <gtest/gtest.h>
#include <limits>

#include "SectionCacheHeader.h"

// Arduino cores may define this function-like macro before project headers.
#define max(a, b) ((a) > (b) ? (a) : (b))
#include "SectionPublisherIdentityWriter.h"
#undef max

TEST(SectionPublisherIdentityWriter, CompilesWithArduinoMaxMacro) {
  EXPECT_EQ(sectionCache::IDENTITY_HEADER_OFFSET, 39u);
}
