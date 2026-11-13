#include <AreaResampler.h>
#include <GfxRenderer.h>
#include <GifToFramebufferConverter.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {
std::vector<uint8_t> fixture() {
  const std::string hex =
      "47494638396108000400810000000000555555aaaaaaffffff21f90401000003002c000000000800040000081500010410304020c181"
      "051102206830614286030302003b";
  std::vector<uint8_t> data;
  for (size_t i = 0; i < hex.size(); i += 2)
    data.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
  // Embed the 8x4 image at (2,2) in a 12x8 canvas. Palette index 3 is transparent.
  data[6] = 12;
  data[8] = 8;
  data[34] = 2;
  data[36] = 2;
  return data;
}

class GifFramebufferTest : public ::testing::Test {
 protected:
  std::filesystem::path imagePath, cachePath;
  int canvasWidth = 12, canvasHeight = 8, frameX = 2, frameY = 2;
  int transparentIndex = 3;
  void SetUp() override {
    const auto root =
        std::filesystem::temp_directory_path() /
        (std::string("crosspoint-gif-framebuffer-") + ::testing::UnitTest::GetInstance()->current_test_info()->name());
    imagePath = root.string() + ".gif";
    cachePath = root.string() + ".pxc";
    writeFixture();
  }
  void writeFixture() {
    auto data = fixture();
    data[6] = static_cast<uint8_t>(canvasWidth);
    data[8] = static_cast<uint8_t>(canvasHeight);
    data[34] = static_cast<uint8_t>(frameX);
    data[36] = static_cast<uint8_t>(frameY);
    data[28] = transparentIndex < 0 ? 0 : 1;
    if (transparentIndex >= 0) data[31] = static_cast<uint8_t>(transparentIndex);
    std::ofstream f(imagePath, std::ios::binary);
    f.write(reinterpret_cast<const char*>(data.data()), data.size());
  }
  void TearDown() override {
    std::filesystem::remove(imagePath);
    std::filesystem::remove(cachePath);
  }
  int expectedLevel(int x, int y) {
    if (x < frameX || x >= frameX + 8 || y < frameY || y >= frameY + 4) return 3;
    const int index = ((x - frameX) + (y - frameY)) % 4;
    return index == transparentIndex ? 3 : index;
  }
  void check(int w, int h, bool caching) {
    GfxRenderer renderer;
    GifToFramebufferConverter decoder;
    RenderConfig config{};
    config.x = 2;
    config.y = 3;
    config.maxWidth = w;
    config.maxHeight = h;
    config.useExactDimensions = true;
    config.useDithering = false;
    if (caching) config.cachePath = cachePath.string();
    ASSERT_TRUE(decoder.decodeToFramebuffer(imagePath.string(), renderer, config));
    std::vector<uint8_t> cache;
    if (caching) {
      std::ifstream f(cachePath, std::ios::binary);
      ASSERT_TRUE(f.is_open());
      cache.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
      ASSERT_EQ(cache.size(), 4u + static_cast<size_t>((w + 3) / 4) * h);
      EXPECT_EQ(cache[0], w);
      EXPECT_EQ(cache[1], 0);
      EXPECT_EQ(cache[2], h);
      EXPECT_EQ(cache[3], 0);
    }
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const int sx = x * canvasWidth / w;
        const int sy = h >= canvasHeight ? y * canvasHeight / h : (y * canvasHeight + h - 1) / h;
        const int level = expectedLevel(sx, sy);
        const auto index = (config.y + y) * GfxRenderer::width / 8 + (config.x + x) / 8;
        const auto bit = uint8_t{0x80} >> ((config.x + x) % 8);
        EXPECT_EQ((renderer.framebuffer[index] & bit) == 0, level < 2) << x << "," << y;
        if (caching) {
          const size_t ci = 4 + y * ((w + 3) / 4) + x / 4;
          EXPECT_EQ((cache[ci] >> (6 - (x % 4) * 2)) & 3, level) << x << "," << y;
        }
      }
    }
  }
};

TEST_F(GifFramebufferTest, DrawsTransparentFrameAndCanvasGaps) { check(12, 8, true); }
TEST_F(GifFramebufferTest, DrawsPartialFrameAtTopWithNonwhiteTransparentColor) {
  canvasHeight = 4;
  frameY = 0;
  transparentIndex = 0;
  writeFixture();
  check(12, 4, true);
}

TEST_F(GifFramebufferTest, DownsamplesCanvasAndWritesFilteredCache) {
  GfxRenderer renderer;
  GifToFramebufferConverter decoder;
  RenderConfig config{};
  config.x = 2;
  config.y = 3;
  config.maxWidth = 3;
  config.maxHeight = 2;
  config.useExactDimensions = true;
  config.useDithering = false;
  config.cachePath = cachePath.string();
  ASSERT_TRUE(decoder.decodeToFramebuffer(imagePath.string(), renderer, config));
  std::ifstream file(cachePath, std::ios::binary);
  const std::vector<uint8_t> cache{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  ASSERT_EQ(cache.size(), 6u);
  for (int y = 0; y < 2; ++y) {
    for (int x = 0; x < 3; ++x) {
      int sum = 0;
      for (int sy = y * 4; sy < (y + 1) * 4; ++sy) {
        for (int sx = x * 4; sx < (x + 1) * 4; ++sx) sum += expectedLevel(sx, sy) * 85;
      }
      const int expected = ((sum + 8) / 16 + 42) / 85;
      EXPECT_EQ((cache[4 + y] >> (6 - x * 2)) & 3, expected) << x << "," << y;
      const auto index = (config.y + y) * GfxRenderer::width / 8 + (config.x + x) / 8;
      const auto bit = uint8_t{0x80} >> ((config.x + x) % 8);
      EXPECT_EQ((renderer.framebuffer[index] & bit) == 0, expected < 2) << x << "," << y;
    }
  }
}

TEST(AreaResamplerTest, FiltersFractionalCoverageAndCrop) {
  AreaResampler filter;
  ASSERT_TRUE(filter.begin(3, 3, 2, 2));
  std::vector<uint8_t> output;
  const auto emit = [](void* context, int, const uint32_t* sums, int divisor) {
    auto& pixels = *static_cast<std::vector<uint8_t>*>(context);
    for (int x = 0; x < 2; ++x) pixels.push_back(static_cast<uint8_t>((sums[x] + divisor / 2) / divisor));
  };
  uint8_t first[] = {99, 0, 0, 255, 99};
  uint8_t second[] = {99, 0, 0, 255, 99};
  uint8_t third[] = {99, 255, 255, 0, 99};
  ASSERT_TRUE(filter.addRow(first, 1, 0, emit, &output));
  ASSERT_TRUE(filter.addRow(second, 1, 1, emit, &output));
  ASSERT_TRUE(filter.addRow(third, 1, 2, emit, &output));
  EXPECT_EQ(output, (std::vector<uint8_t>{0, 170, 170, 113}));
  EXPECT_TRUE(filter.complete());
}
}  // namespace
