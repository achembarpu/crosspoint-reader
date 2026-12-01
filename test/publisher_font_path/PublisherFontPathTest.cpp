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
