#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "SectionCacheHeader.h"
#include "SectionPath.h"
#include "SectionTableWriter.h"

namespace {
struct File {
  std::vector<uint8_t> data;
  size_t pos = 0;
  size_t limit = SIZE_MAX;
  bool failSeek = false;
  int failReadAt = -1, failSeekAt = -1;
  unsigned reads = 0, seeks = 0;
  int read(void* dst, size_t size) {
    if (static_cast<int>(reads++) == failReadAt) return -1;
    const size_t n = std::min({size, data.size() - pos, limit});
    std::memcpy(dst, data.data() + pos, n);
    pos += n;
    limit -= n;
    return static_cast<int>(n);
  }
  bool seek(size_t offset) {
    if (static_cast<int>(seeks++) == failSeekAt || failSeek || offset > data.size()) return false;
    pos = offset;
    return true;
  }
  size_t size() const { return data.size(); }
};

template <typename T>
void append(std::vector<uint8_t>& data, const T& value) {
  const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
  data.insert(data.end(), bytes, bytes + sizeof(T));
}

File fixture(const ReaderRenderSpec& s, bool partial) {
  File f;
  append(f.data, uint8_t(partial ? 208 : 74));
  append(f.data, s.fontId);
  append(f.data, s.lineCompression);
  append(f.data, s.extraParagraphSpacing);
  append(f.data, s.paragraphIndentSpaces);
  append(f.data, s.paragraphAlignment);
  append(f.data, s.viewportWidth);
  append(f.data, s.viewportHeight);
  append(f.data, s.hyphenationEnabled);
  append(f.data, s.embeddedStyle);
  append(f.data, s.imageRendering);
  append(f.data, s.focusReadingEnabled);
  append(f.data, s.characterSpacing);
  append(f.data, s.wordSpacingPercent);
  append(f.data, uint16_t(2));
  append(f.data, uint32_t(44));
  append(f.data, uint32_t(44));
  append(f.data, uint32_t(44));
  append(f.data, uint32_t(44));
  append(f.data, uint32_t(48));
  EXPECT_EQ(f.data.size(), sectionCache::HEADER_SIZE);
  f.data.resize(56, 0);
  append(f.data, uint32_t(120));
  append(f.data, uint32_t(240));
  return f;
}
}  // namespace

TEST(SectionPath, MissingAncestorIsAbsenceButUnreadableParentsAreNot) {
  const auto missingSections = [](const std::string& path) { return path == "/cache/sections"; };
  EXPECT_TRUE(section_path::definitelyAbsent("/cache/sections/0.bin.part", missingSections));
  EXPECT_TRUE(section_path::definitelyAbsent("/cache/sections/0.bin", missingSections));
  EXPECT_FALSE(section_path::definitelyAbsent("/cache/sections/0.bin.part", [](const std::string&) { return false; }));
}

TEST(SectionCacheHeader, ValidAndSettingsMismatch) {
  ReaderRenderSpec spec;
  spec.fontId = 123;
  spec.viewportWidth = 480;
  spec.viewportHeight = 800;
  auto file = fixture(spec, false);
  sectionCache::Header out;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 74, 208, out), sectionCache::LoadResult::Loaded);
  EXPECT_EQ(out.pageCount, 2);
  EXPECT_FALSE(out.partial);
  EXPECT_EQ(file.reads, 1u);
  EXPECT_EQ(file.seeks, 0u);
  file = fixture(spec, false);
  ++spec.fontId;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 74, 208, out), sectionCache::LoadResult::Rebuild);
  file = fixture(spec, false);
  ++spec.fontId;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 74, 208, out, true), sectionCache::LoadResult::Loaded);
  EXPECT_EQ(out.pageCount, 2);
  file = fixture(spec, false);
  file.data[0] = 73;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 74, 208, out), sectionCache::LoadResult::Rebuild);
}

TEST(SectionCacheHeader, PreviousLayoutVersionsAreRebuilt) {
  ReaderRenderSpec spec;
  sectionCache::Header out;
  for (const uint8_t oldVersion : {uint8_t(75), uint8_t(207)}) {
    auto file = fixture(spec, false);
    file.data[0] = oldVersion;
    EXPECT_EQ(sectionCache::readHeader(file, spec, 76, 206, out), sectionCache::LoadResult::Rebuild);
  }
}

TEST(SectionCacheHeader, ShortReadsAndPartialTrailerErrorsAreUnavailable) {
  ReaderRenderSpec spec;
  sectionCache::Header out;
  for (size_t n = 0; n < sectionCache::HEADER_SIZE; ++n) {
    auto file = fixture(spec, false);
    file.limit = n;
    EXPECT_EQ(sectionCache::readHeader(file, spec, 74, 208, out), sectionCache::LoadResult::Unavailable) << n;
  }
  auto file = fixture(spec, true);
  EXPECT_EQ(sectionCache::readHeader(file, spec, 74, 208, out), sectionCache::LoadResult::Loaded);
  EXPECT_TRUE(out.partial);
  EXPECT_EQ(out.partialBytesConsumed, 120u);
  EXPECT_EQ(out.partialTotalBytes, 240u);
  file = fixture(spec, true);
  file.failSeek = true;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 74, 208, out), sectionCache::LoadResult::Unavailable);
  file = fixture(spec, true);
  file.limit = sectionCache::HEADER_SIZE + sizeof(uint32_t);
  EXPECT_EQ(sectionCache::readHeader(file, spec, 74, 208, out), sectionCache::LoadResult::Unavailable);
  file = fixture(spec, true);
  file.data.resize(60);
  EXPECT_EQ(sectionCache::readHeader(file, spec, 74, 208, out), sectionCache::LoadResult::Unavailable);
}

TEST(SectionCacheHeader, ShortOldOrIncompleteHeaderCanBeRebuilt) {
  ReaderRenderSpec spec;
  sectionCache::Header out;
  for (uint8_t oldVersion : {uint8_t(0), uint8_t(73)}) {
    auto file = fixture(spec, false);
    file.data = {oldVersion};
    EXPECT_EQ(sectionCache::readHeader(file, spec, 74, 208, out), sectionCache::LoadResult::Rebuild);
    EXPECT_EQ(file.reads, 1u);
  }
  auto current = fixture(spec, false);
  current.data.resize(1);
  EXPECT_EQ(sectionCache::readHeader(current, spec, 74, 208, out), sectionCache::LoadResult::Unavailable);
}

TEST(SectionCachePageLookup, ReadsBothHeaderOffsetsTogetherAndPositionsAtPage) {
  File file;
  file.data.resize(128);
  const uint32_t offsets[5] = {64, 72, 80, 88, 96};
  const uint32_t pagePositions[2] = {48, 52};
  const uint32_t visibleOffsets[2] = {10, 42};
  std::memcpy(file.data.data() + sectionCache::HEADER_SIZE - sizeof(offsets), offsets, sizeof(offsets));
  std::memcpy(file.data.data() + offsets[0], pagePositions, sizeof(pagePositions));
  std::memcpy(file.data.data() + offsets[4], visibleOffsets, sizeof(visibleOffsets));
  uint32_t visible = 0;
  EXPECT_TRUE(sectionCache::seekToPage(file, 1, visible));
  EXPECT_EQ(file.pos, 52u);
  EXPECT_EQ(visible, 42u);
  EXPECT_EQ(file.seeks, 4u);
  EXPECT_EQ(file.reads, 3u);
}

TEST(SectionCachePageLookup, RejectsFailedOperationsAndInvalidOffsets) {
  File valid;
  valid.data.resize(128);
  const uint32_t offsets[5] = {64, 72, 80, 88, 96};
  const uint32_t pagePosition = 48;
  std::memcpy(valid.data.data() + sectionCache::HEADER_SIZE - sizeof(offsets), offsets, sizeof(offsets));
  std::memcpy(valid.data.data() + offsets[0], &pagePosition, sizeof(pagePosition));
  for (int failed = 0; failed < 4; ++failed) {
    auto file = valid;
    file.failSeekAt = failed;
    uint32_t visible = 0;
    EXPECT_FALSE(sectionCache::seekToPage(file, 0, visible)) << failed;
  }
  for (int failed = 0; failed < 3; ++failed) {
    auto file = valid;
    file.failReadAt = failed;
    uint32_t visible = 0;
    EXPECT_FALSE(sectionCache::seekToPage(file, 0, visible)) << failed;
  }
  for (size_t bytes = 0; bytes < sizeof(offsets) + 2 * sizeof(uint32_t); ++bytes) {
    auto file = valid;
    file.limit = bytes;
    uint32_t visible = 0;
    EXPECT_FALSE(sectionCache::seekToPage(file, 0, visible)) << bytes;
  }
  for (uint32_t invalid : {uint32_t(0), uint32_t(127), UINT32_MAX}) {
    for (size_t field : {size_t(0), size_t(4)}) {
      auto file = valid;
      std::memcpy(file.data.data() + sectionCache::HEADER_SIZE - sizeof(offsets) + field * sizeof(uint32_t), &invalid,
                  sizeof(invalid));
      uint32_t visible = 0;
      EXPECT_FALSE(sectionCache::seekToPage(file, 0, visible)) << invalid << ":" << field;
    }
  }
  auto file = valid;
  uint32_t visible = 0;
  EXPECT_FALSE(sectionCache::seekToPage(file, UINT32_MAX, visible));
  const uint32_t invalidPagePosition = 0;
  std::memcpy(file.data.data() + offsets[0], &invalidPagePosition, sizeof(invalidPagePosition));
  EXPECT_FALSE(sectionCache::seekToPage(file, 0, visible));
}

TEST(SectionTableWriter, PreservesPodBytesAndBatchesWrites) {
  struct Entry {
    uint32_t value;
  };
  struct Sink {
    std::vector<uint8_t> bytes;
    size_t calls = 0;
    size_t write(const void* data, size_t size) {
      ++calls;
      const auto* begin = static_cast<const uint8_t*>(data);
      bytes.insert(bytes.end(), begin, begin + size);
      return size;
    }
  };
  for (size_t size : {0u, 1u, 31u, 32u, 33u, 513u, 60000u}) {
    std::vector<Entry> entries;
    std::vector<uint8_t> expected;
    for (size_t i = 0; i < size; ++i) {
      const auto value = static_cast<uint32_t>(i * 17 + 3);
      entries.push_back({value});
      append(expected, value);
    }
    Sink sink;
    ASSERT_TRUE(sectionCache::writeTable<uint32_t>(sink, entries, [](const Entry& entry) { return entry.value; }));
    EXPECT_EQ(sink.bytes, expected) << size;
    EXPECT_EQ(sink.calls, (size + 31) / 32) << size;
  }
}

TEST(SectionTableWriter, StopsOnFailedOrShortBatch) {
  struct Sink {
    size_t calls = 0;
    size_t failAt;
    bool shortWrite;
    size_t write(const void*, size_t size) {
      if (calls++ != failAt) return size;
      return shortWrite ? size - 1 : 0;
    }
  };
  const std::vector<uint16_t> entries(65, 3);
  for (bool shortWrite : {false, true}) {
    for (size_t fail = 0; fail < 3; ++fail) {
      Sink sink{0, fail, shortWrite};
      EXPECT_FALSE(sectionCache::writeTable<uint16_t>(sink, entries, [](uint16_t entry) { return entry; }));
      EXPECT_EQ(sink.calls, fail + 1);
    }
  }
}
