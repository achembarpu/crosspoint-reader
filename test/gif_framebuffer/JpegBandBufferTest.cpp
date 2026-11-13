#include <AreaResampler.h>
#include <JpegBandBuffer.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

namespace {
struct FilteredRows {
  AreaResampler filter;
  std::vector<uint8_t> pixels;
};

void collectFiltered(void* context, int, const uint32_t* sums, int divisor) {
  auto& rows = *static_cast<FilteredRows*>(context);
  for (int x = 0; x < 2; ++x) rows.pixels.push_back(static_cast<uint8_t>((sums[x] + divisor / 2) / divisor));
}

bool filterRow(void* context, uint8_t* pixels, int y) {
  auto& rows = *static_cast<FilteredRows*>(context);
  return rows.filter.addRow(pixels, 0, y, collectFiltered, &rows);
}

TEST(JpegBandBufferTest, FiltersAcrossBlocksBandsAndCroppedEdges) {
  const uint8_t source[] = {99, 0, 0, 255, 99, 99, 0, 0, 255, 99, 99, 255, 255, 0, 99};
  uint8_t buffer[6];
  FilteredRows rows;
  ASSERT_TRUE(rows.filter.begin(3, 3, 2, 2));
  JpegBandBuffer band;
  band.begin(buffer, 2, 5, 3, 1, 0, 3, 3, filterRow, &rows);
  ASSERT_TRUE(band.addBlock(source, 5, 0, 0, 2, 2));
  ASSERT_TRUE(band.addBlock(source + 2, 5, 2, 0, 3, 2));
  ASSERT_TRUE(band.addBlock(source + 10, 5, 0, 2, 2, 1));
  ASSERT_TRUE(band.addBlock(source + 12, 5, 2, 2, 3, 1));
  ASSERT_TRUE(band.finish());
  EXPECT_TRUE(rows.filter.complete());
  EXPECT_EQ(rows.pixels, (std::vector<uint8_t>{0, 170, 170, 113}));
}

TEST(JpegBandBufferTest, RejectsIncompleteAndOutOfOrderBlocks) {
  uint8_t buffer[6]{};
  const uint8_t pixels[6]{};
  FilteredRows rows;
  JpegBandBuffer band;
  band.begin(buffer, 2, 3, 2, 0, 0, 3, 2, filterRow, &rows);
  EXPECT_FALSE(band.addBlock(pixels, 3, 1, 0, 2, 2));
  ASSERT_TRUE(band.addBlock(pixels, 3, 0, 0, 2, 2));
  EXPECT_FALSE(band.finish());
  EXPECT_FALSE(band.addBlock(pixels, 3, 2, 1, 1, 1));
}
}  // namespace
