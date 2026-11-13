#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "SectionCacheHeader.h"
#include "SectionPath.h"

namespace {
struct File {
  std::vector<uint8_t> data;
  size_t pos = 0;
  size_t limit = SIZE_MAX;
  bool failSeek = false;
  unsigned reads = 0, seeks = 0;
  int read(void* dst, size_t size) {
    ++reads;
    const size_t n = std::min({size, data.size() - pos, limit});
    std::memcpy(dst, data.data() + pos, n);
    pos += n;
    limit -= n;
    return static_cast<int>(n);
  }
  bool seek(size_t offset) {
    ++seeks;
    if (failSeek || offset > data.size()) return false;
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
  append(f.data, s.publisherFonts);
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
