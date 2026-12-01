#include <PublisherFontPath.h>
#include <gtest/gtest.h>

#include <string_view>

namespace {
using publisherFontPath::Result;
void expectPath(std::string_view base, std::string_view source, std::string_view expected) {
  char output[256]{};
  size_t size = 0;
  ASSERT_EQ(publisherFontPath::resolve(base, source, output, sizeof(output), size), Result::Ok);
  EXPECT_EQ(std::string_view(output, size), expected);
}
void expectInvalid(std::string_view base, std::string_view source) {
  char output[256]{};
  size_t size = 0;
  EXPECT_EQ(publisherFontPath::resolve(base, source, output, sizeof(output), size), Result::Invalid);
}
}  // namespace

TEST(PublisherFontPath, ResolvesRelativeNamesWithoutChangingCase) {
  expectPath("OPS/css/", "../fonts/My%20Font.ttf", "OPS/fonts/My Font.ttf");
  expectPath("OPS/./", "fonts/./Face.otf", "OPS/fonts/Face.otf");
  expectPath("OPS/", "../Font.ttf", "Font.ttf");
  expectPath({}, "Font.ttf", "Font.ttf");
  expectPath("OPS/", "font%23one%3Fv%3A1.ttf", "OPS/font#one?v:1.ttf");
  expectPath("OPS/", " font.ttf ", "OPS/ font.ttf ");
}

TEST(PublisherFontPath, DoesNotDecodeAnAlreadyLiteralStylesheetDirectory) {
  expectPath("OPS/css%20raw/", "font%20one.ttf", "OPS/css%20raw/font one.ttf");
  expectPath("OPS/css raw/", "font%20one.ttf", "OPS/css raw/font one.ttf");
  expectPath("OPS/css%20raw/", "font%2520one.ttf", "OPS/css%20raw/font%20one.ttf");
}

TEST(PublisherFontPath, RejectsAmbiguousOrEscapingMembers) {
  for (const char* path :
       {"/absolute.ttf", "../font.ttf", "OPS/../../font.ttf", "OPS//font.ttf", "OPS/", "OPS/%2Ffont.ttf",
        "OPS/%5cfont.ttf", "OPS/%00font.ttf", "OPS/%zzfont.ttf", "OPS/%2e%2e/%2e%2e/font.ttf",
        "https://example/font.ttf", "OPS/font.ttf?x", "OPS/font.ttf#x", "OPS/font\\name.ttf"})
    expectInvalid({}, path);
  expectInvalid("/absolute/", "font.ttf");
  expectInvalid("OPS", "font.ttf");
}

TEST(PublisherFontPath, EnforcesOutputBound) {
  char output[8]{};
  size_t size = 0;
  EXPECT_EQ(publisherFontPath::resolve({}, "1234567", output, sizeof(output), size), Result::Ok);
  EXPECT_EQ(publisherFontPath::resolve({}, "12345678", output, sizeof(output), size), Result::TooLong);
}

#include <PublisherFontSources.h>

TEST(PublisherFontSources, DeduplicatesOnlyExactResolvedMembersAndKeepsFaceMapping) {
  PublisherFontTable table;
  uint8_t family = 0;
  ASSERT_EQ(table.internFamily("Example", family), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 0, "OPS/css%20raw/", "../font%20one.ttf"), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 1, "OPS/", "font one.ttf"), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 2, "OPS/css%20raw/", "font%20one.ttf"), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 3, "OPS/css raw/", "font%20one.ttf"), PublisherFontTable::Result::Ok);
  PublisherFontSources sources;
  ASSERT_EQ(sources.build(table), PublisherFontSources::Result::Ok);
  ASSERT_EQ(sources.count(), 3);
  EXPECT_EQ(sources.paths()[0], "OPS/font one.ttf");
  EXPECT_EQ(sources.paths()[1], "OPS/css%20raw/font one.ttf");
  EXPECT_EQ(sources.paths()[2], "OPS/css raw/font one.ttf");
  EXPECT_EQ(sources.sourceForFace(0), 0);
  EXPECT_EQ(sources.sourceForFace(1), 0);
  EXPECT_EQ(sources.sourceForFace(2), 1);
  EXPECT_EQ(sources.sourceForFace(3), 2);
}

TEST(PublisherFontSources, InvalidPathsNeverBecomeProbeNamesAndRebuildReplacesPlan) {
  PublisherFontTable table;
  uint8_t family = 0;
  ASSERT_EQ(table.internFamily("Example", family), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 0, "OPS/", "good.ttf"), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 1, "OPS/", "../../escape.ttf"), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 2, "OPS/", "bad%2fother.ttf"), PublisherFontTable::Result::Ok);
  PublisherFontSources sources;
  ASSERT_EQ(sources.build(table), PublisherFontSources::Result::Ok);
  ASSERT_EQ(sources.count(), 1);
  EXPECT_EQ(sources.paths()[0], "OPS/good.ttf");
  EXPECT_EQ(sources.sourceForFace(1), PublisherFontSources::INVALID_SOURCE);
  EXPECT_EQ(sources.sourceForFace(2), PublisherFontSources::INVALID_SOURCE);
  EXPECT_EQ(sources.sourceForFace(3), PublisherFontSources::INVALID_SOURCE);
  PublisherFontTable empty;
  ASSERT_EQ(sources.build(empty), PublisherFontSources::Result::Ok);
  EXPECT_EQ(sources.count(), 0);
  EXPECT_EQ(sources.sourceForFace(0), PublisherFontSources::INVALID_SOURCE);
}
