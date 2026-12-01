#include <HalStorage.h>
#include <SdCardFontRegistry.h>
#include <gtest/gtest.h>

#include <string>

namespace {
void addFace(const std::string& filename, uint16_t weight, bool italic) {
  const char bytes[12] = {static_cast<char>(weight >> 8), static_cast<char>(weight), static_cast<char>(italic)};
  fake::add("/fonts/Family/" + filename, std::string(bytes, sizeof(bytes)));
}

class VectorFontRegistryTest : public ::testing::Test {
 protected:
  void SetUp() override { fake::reset(); }
  void TearDown() override { fake::reset(); }
  void expectFace(uint8_t role, const char* name) {
    const auto* family = registry.findFamily("Family");
    ASSERT_NE(family, nullptr);
    const auto* file = family->findFile(0, role);
    ASSERT_NE(file, nullptr);
    EXPECT_STREQ(file->name.get(), name);
  }
  SdCardFontRegistry registry;
};

TEST_F(VectorFontRegistryTest, ExplicitStylesOverrideIncorrectMetadata) {
  for (const char* style : {"Regular", "Bold", "Italic", "BoldItalic"})
    addFace(std::string("Family-") + style + ".ttf", 400, false);
  ASSERT_TRUE(registry.discover());
  for (uint8_t role = 0; role < 4; ++role) {
    static constexpr const char* names[] = {"Family-Regular.ttf", "Family-Bold.ttf", "Family-Italic.ttf",
                                            "Family-BoldItalic.ttf"};
    expectFace(role, names[role]);
  }
  EXPECT_EQ(registry.findFamily("Family")->files.size(), 4u);
}

TEST_F(VectorFontRegistryTest, MetadataStillResolvesUnlabelledFaces) {
  addFace("A.ttf", 400, false);
  addFace("B.ttf", 700, false);
  addFace("C.ttf", 400, true);
  addFace("D.ttf", 700, true);
  ASSERT_TRUE(registry.discover());
  expectFace(0, "A.ttf");
  expectFace(1, "B.ttf");
  expectFace(2, "C.ttf");
  expectFace(3, "D.ttf");
}

TEST_F(VectorFontRegistryTest, FamilyNameWordsDoNotOverrideInspectedStyles) {
  addFace("Boldface-A.ttf", 400, false);
  addFace("Boldface-B.ttf", 700, false);
  addFace("Italicworks-A.ttf", 400, true);
  addFace("Italicworks-B.ttf", 700, true);
  ASSERT_TRUE(registry.discover());
  expectFace(0, "Boldface-A.ttf");
  expectFace(1, "Boldface-B.ttf");
  expectFace(2, "Italicworks-A.ttf");
  expectFace(3, "Italicworks-B.ttf");
}

TEST_F(VectorFontRegistryTest, UnreadableMetadataUsesStyleSuffixHints) {
  addFace("Family-Regular.ttf", 400, false);
  addFace("Family-SemiBold.ttf", 700, false);
  fake::failRead = 1;  // Fail the SemiBold metadata read after Regular succeeds.
  ASSERT_TRUE(registry.discover());
  EXPECT_TRUE(fake::failureTriggered);
  expectFace(0, "Family-Regular.ttf");
  expectFace(1, "Family-SemiBold.ttf");
}

TEST_F(VectorFontRegistryTest, InspectedMetadataOverridesNonExplicitSuffixHint) {
  addFace("Family-SemiBold.ttf", 400, false);
  addFace("Other.ttf", 700, false);
  ASSERT_TRUE(registry.discover());
  expectFace(0, "Family-SemiBold.ttf");
  expectFace(1, "Other.ttf");
}

TEST_F(VectorFontRegistryTest, UnsupportedMetadataUsesStyleSuffixHints) {
  addFace("Family-Regular.ttf", 400, false);
  fake::add("/fonts/Family/Family-SemiBold.ttf", std::string(11, '\0'));
  ASSERT_TRUE(registry.discover());
  expectFace(0, "Family-Regular.ttf");
  expectFace(1, "Family-SemiBold.ttf");
}

TEST_F(VectorFontRegistryTest, DuplicateRolesAreDeterministicAndNeverReuseFaces) {
  addFace("Family-Regular.ttf", 400, false);
  addFace("B-Bold.ttf", 900, false);
  addFace("A-Bold.ttf", 700, false);
  addFace("Family-Italic.ttf", 400, true);
  ASSERT_TRUE(registry.discover());
  expectFace(0, "Family-Regular.ttf");
  expectFace(1, "A-Bold.ttf");
  expectFace(2, "Family-Italic.ttf");
  EXPECT_EQ(registry.findFamily("Family")->findFile(0, 3), nullptr);
  EXPECT_EQ(registry.findFamily("Family")->files.size(), 3u);
}

TEST_F(VectorFontRegistryTest, UnreadableMetadataKeepsFilenameFallback) {
  addFace("Family-Regular.ttf", 400, false);
  addFace("Family-Italic.ttf", 400, true);
  fake::failRead = 0;
  ASSERT_TRUE(registry.discover());
  EXPECT_TRUE(fake::failureTriggered);
  expectFace(0, "Family-Regular.ttf");
  expectFace(2, "Family-Italic.ttf");
}

TEST_F(VectorFontRegistryTest, BitmapFamilyStillTakesPrecedence) {
  addFace("Family-Regular.ttf", 400, false);
  fake::add("/fonts/Family/Family_14.cpfont", "bitmap");
  ASSERT_TRUE(registry.discover());
  ASSERT_NE(registry.findFamily("Family"), nullptr);
  EXPECT_FALSE(registry.findFamily("Family")->vector);
  EXPECT_NE(registry.findFamily("Family")->findFile(14), nullptr);
}
}  // namespace
