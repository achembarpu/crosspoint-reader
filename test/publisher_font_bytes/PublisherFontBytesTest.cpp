#include <PublisherFontBytes.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
size_t freeBytes = publisherFontBytes::MAX_RESIDENT_BYTES + publisherFontBytes::PSRAM_HEADROOM;
size_t largestBlock = publisherFontBytes::MAX_FACE_BYTES;
size_t liveBytes = 0;
size_t peakBytes = 0;
size_t allocCalls = 0;
bool failAllocation = false;
}
void HalMemory::PsramDeleter::operator()(uint8_t* bytes) const {
  if (!bytes) return;
  size_t size;
  memcpy(&size, bytes - sizeof(size), sizeof(size));
  liveBytes -= size;
  std::free(bytes - sizeof(size));
}
HalMemory::PsramBuffer HalMemory::allocatePsram(size_t bytes) {
  ++allocCalls;
  if (failAllocation) return {};
  auto* raw = static_cast<uint8_t*>(std::malloc(sizeof(bytes) + bytes));
  if (!raw) return {};
  memcpy(raw, &bytes, sizeof(bytes));
  liveBytes += bytes;
  peakBytes = std::max(peakBytes, liveBytes);
  return HalMemory::PsramBuffer(raw + sizeof(bytes));
}
HalMemory::HeapStats HalMemory::getPsramHeap() { return {freeBytes, freeBytes, freeBytes, largestBlock}; }

namespace {
class PublisherFontBytesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    freeBytes = publisherFontBytes::MAX_RESIDENT_BYTES + publisherFontBytes::PSRAM_HEADROOM;
    largestBlock = publisherFontBytes::MAX_FACE_BYTES;
    liveBytes = peakBytes = allocCalls = 0;
    failAllocation = false;
  }
};
}

TEST_F(PublisherFontBytesTest, ExactReadsRequireEveryByteAndKeepEarlierResultOnFailure) {
  using namespace publisherFontBytes;
  Buffer buffer;
  auto successful = [](Print& sink) { const uint8_t bytes[] = {1, 2, 3}; return sink.write(bytes, 3) == 3; };
  ASSERT_EQ(read(3, true, 0, successful, buffer), Result::Ready);
  ASSERT_EQ(buffer.size, 3);
  EXPECT_EQ(buffer.bytes[1], 2);
  EXPECT_EQ(read(4, true, buffer.capacity, successful, buffer), Result::Unavailable);
  ASSERT_EQ(buffer.size, 3);
  EXPECT_EQ(buffer.bytes[1], 2);
  auto failed = [](Print&) { return false; };
  EXPECT_EQ(read(3, true, buffer.capacity, failed, buffer), Result::Unavailable);
  EXPECT_EQ(buffer.bytes[1], 2);
}

TEST_F(PublisherFontBytesTest, ProtectedUnknownSizeGrowsOneBufferAtATime) {
  using namespace publisherFontBytes;
  std::vector<uint8_t> plain(9000, 0x5a);
  size_t attempts = 0;
  auto source = [&](Print& sink) { ++attempts; return sink.write(plain.data(), plain.size()) == plain.size(); };
  Buffer output;
  ASSERT_EQ(read(0, false, 0, source, output), Result::Ready);
  EXPECT_EQ(attempts, 3);
  EXPECT_EQ(output.size, plain.size());
  EXPECT_EQ(output.capacity, 16384);
  EXPECT_EQ(peakBytes, 16384);
  EXPECT_EQ(output.bytes[8999], 0x5a);
}

TEST_F(PublisherFontBytesTest, ResidentHeadroomAndFragmentationPreventReadBeforeAllocation) {
  using namespace publisherFontBytes;
  Buffer output;
  size_t reads = 0;
  auto source = [&](Print&) { ++reads; return true; };
  EXPECT_EQ(read(1024, true, MAX_RESIDENT_BYTES - 1023, source, output), Result::Unavailable);
  freeBytes = PSRAM_HEADROOM + 1023;
  EXPECT_EQ(read(1024, true, 0, source, output), Result::Unavailable);
  freeBytes = PSRAM_HEADROOM + 1024;
  largestBlock = 1023;
  EXPECT_EQ(read(1024, true, 0, source, output), Result::Unavailable);
  largestBlock = 1024;
  failAllocation = true;
  EXPECT_EQ(read(1024, true, 0, source, output), Result::Unavailable);
  EXPECT_EQ(reads, 0);
  EXPECT_EQ(allocCalls, 1);
}

TEST_F(PublisherFontBytesTest, OversizeAndFailedProtectedStreamsRemainUnavailable) {
  using namespace publisherFontBytes;
  Buffer output;
  size_t reads = 0;
  auto failure = [&](Print&) { ++reads; return false; };
  EXPECT_EQ(read(MAX_FACE_BYTES + 1, true, 0, failure, output), Result::Unavailable);
  EXPECT_EQ(read(0, false, 0, failure, output), Result::Unavailable);
  EXPECT_EQ(reads, 1);
  std::vector<uint8_t> huge(MAX_FACE_BYTES + 1, 0x77);
  auto overflow = [&](Print& sink) { ++reads; return sink.write(huge.data(), huge.size()) == huge.size(); };
  EXPECT_EQ(read(MAX_FACE_BYTES, false, 0, overflow, output), Result::Unavailable);
  EXPECT_EQ(reads, 2);
  EXPECT_EQ(liveBytes, 0);
  EXPECT_EQ(peakBytes, MAX_FACE_BYTES);
}

TEST_F(PublisherFontBytesTest, FourResidentFacesShareOneBudgetAndFifthCannotDisplaceThem) {
  using namespace publisherFontBytes;
  std::array<Buffer, 4> faces;
  std::vector<uint8_t> plain(1024 * 1024, 0x31);
  auto source = [&](Print& sink) { return sink.write(plain.data(), plain.size()) == plain.size(); };
  size_t resident = 0;
  for (auto& face : faces) {
    ASSERT_EQ(read(plain.size(), true, resident, source, face), Result::Ready);
    resident += face.capacity;
  }
  EXPECT_EQ(resident, MAX_RESIDENT_BYTES);
  EXPECT_EQ(peakBytes, MAX_RESIDENT_BYTES);
  Buffer fifth;
  EXPECT_EQ(read(1, true, resident, source, fifth), Result::Unavailable);
  for (const auto& face : faces) {
    ASSERT_EQ(face.size, plain.size());
    EXPECT_EQ(face.bytes[0], 0x31);
  }
}
