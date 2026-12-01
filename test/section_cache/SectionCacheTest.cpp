#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <vector>

#include "SectionAnchorMap.h"
#include "SectionCacheHeader.h"
#include "SectionPath.h"
#include "SectionReplacement.h"
#include "SectionTableWriter.h"
#include "SectionPublisherIdentityWriter.h"

namespace {
struct File {
  std::vector<uint8_t> data;
  size_t pos = 0;
  size_t limit = SIZE_MAX;
  bool failSeek = false;
  int failReadAt = -1, failSeekAt = -1;
  unsigned reads = 0, seeks = 0, writes = 0;
  int failWriteAt = -1;
  size_t writeLimit = SIZE_MAX;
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
  size_t write(const uint8_t* src, size_t count) {
    if (static_cast<int>(writes++) == failWriteAt) return 0;
    count = std::min(count, writeLimit);
    if (pos + count > data.size()) data.resize(pos + count);
    std::memcpy(data.data() + pos, src, count);
    pos += count;
    return count;
  }
  size_t size() const { return data.size(); }
  size_t position() const { return pos; }
};

template <typename T>
void append(std::vector<uint8_t>& data, const T& value) {
  const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
  data.insert(data.end(), bytes, bytes + sizeof(T));
}

File fixture(const ReaderRenderSpec& s, bool partial) {
  File f;
  append(f.data, uint8_t(partial ? 202 : 80));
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
  append(f.data, s.cssGeneration);
  append(f.data, READER_LAYOUT_REVISION);
  append(f.data, uint8_t(0));
  append(f.data, uint32_t(0));
  append(f.data, uint32_t(0));
  append(f.data, uint16_t(2));
  const uint32_t lut = sectionCache::HEADER_SIZE;
  const uint32_t anchors = lut + 8;
  const uint32_t paragraphs = anchors + 2;
  const uint32_t listItems = paragraphs + 6;
  const uint32_t visible = listItems + 4;
  append(f.data, lut);
  append(f.data, anchors);
  append(f.data, paragraphs);
  append(f.data, listItems);
  append(f.data, visible);
  EXPECT_EQ(f.data.size(), sectionCache::HEADER_SIZE);
  f.data.resize(visible, 0);
  append(f.data, uint32_t(120));
  append(f.data, uint32_t(240));
  if (partial) {
    append(f.data, uint32_t(120));
    append(f.data, uint32_t(240));
  }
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
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, out), sectionCache::LoadResult::Loaded);
  EXPECT_EQ(out.pageCount, 2);
  EXPECT_FALSE(out.partial);
  EXPECT_EQ(file.reads, 1u);
  EXPECT_EQ(file.seeks, 0u);
  file = fixture(spec, false);
  ++spec.fontId;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, out), sectionCache::LoadResult::Rebuild);
  file = fixture(spec, false);
  ++spec.fontId;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, out, true), sectionCache::LoadResult::Loaded);
  EXPECT_EQ(out.pageCount, 2);
  file = fixture(spec, false);
  file.data[0] = 73;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, out), sectionCache::LoadResult::Rebuild);
}

TEST(SectionCacheHeader, FullCssGenerationMustMatchEvenForLookup) {
  ReaderRenderSpec spec;
  spec.cssGeneration[0] = 1;
  auto file = fixture(spec, false);
  spec.cssGeneration[15] = 2;
  sectionCache::Header header;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, true), sectionCache::LoadResult::Rebuild);
  file = fixture(spec, false);
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, true), sectionCache::LoadResult::Loaded);
}

TEST(SectionCacheHeader, RendererRevisionMustMatchEvenForLookup) {
  ReaderRenderSpec spec;
  auto file = fixture(spec, false);
  file.data[sectionCache::LEGACY_HEADER_SIZE - sizeof(uint16_t) - 5 * sizeof(uint32_t) + 16]++;
  sectionCache::Header header;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, true), sectionCache::LoadResult::Rebuild);
  file = fixture(spec, false);
  file.data[sectionCache::LEGACY_HEADER_SIZE - sizeof(uint16_t) - 5 * sizeof(uint32_t) + 16] = 1;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, true, true), sectionCache::LoadResult::Loaded);
}

TEST(SectionCacheHeader, UnknownShapingExtensionIsUnavailableEvenForRecoveryInspection) {
  ReaderRenderSpec spec;
  for (size_t field : {39u, 40u, 44u}) {
    auto file = fixture(spec, false);
    file.data[field] = 1;
    sectionCache::Header header;
    EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, true, true),
              sectionCache::LoadResult::Unavailable) << field;
  }
}

namespace {
File publisherFixture(const ReaderRenderSpec& spec, bool partial) {
  File file = fixture(spec, partial);
  file.data[39] = 1;
  const uint32_t offset = static_cast<uint32_t>(file.data.size());
  const uint32_t length = 2 + 2 + publisherFontManifest::ENTRY_BYTES;
  std::memcpy(file.data.data() + 40, &offset, sizeof(offset));
  std::memcpy(file.data.data() + 44, &length, sizeof(length));
  file.data.insert(file.data.end(), {1, 1, 1, 1, 1, 0, 0});
  file.data.insert(file.data.end(), publisherFontManifest::DIGEST_BYTES, 0x5a);
  return file;
}
struct IdentityResolver {
  bool changed = false;
  bool unavailable = false;
  unsigned calls = 0, changeAt = 0;
  static publisherFontManifest::ResolveResult resolve(void* ctx, uint8_t family, uint8_t style, uint8_t& face,
                                                       publisherFontManifest::Digest& digest) {
    auto& self = *static_cast<IdentityResolver*>(ctx);
    if (self.unavailable || family != 1 || style != 0) return publisherFontManifest::ResolveResult::Unavailable;
    ++self.calls;
    face = self.changed || (self.changeAt && self.calls >= self.changeAt) ? 1 : 0;
    digest.fill(0x5a);
    return publisherFontManifest::ResolveResult::Available;
  }
  sectionCache::IdentityOptions verified() { return {sectionCache::IdentityMode::VerifySources, resolve, this}; }
};
}  // namespace

TEST(SectionCacheHeader, PublisherIdentityRequiresVerifiedSourceBeforePageUse) {
  ReaderRenderSpec spec;
  IdentityResolver resolver;
  sectionCache::Header header;
  auto mismatched = publisherFixture(spec, false);
  ++spec.fontId;
  EXPECT_EQ(sectionCache::readHeader(mismatched, spec, 80, 202, header, true, false, resolver.verified()),
            sectionCache::LoadResult::Unavailable);
  --spec.fontId;
  mismatched = publisherFixture(spec, false);
  spec.cssGeneration[0] = 1;
  EXPECT_EQ(sectionCache::readHeader(mismatched, spec, 80, 202, header, false, true, resolver.verified()),
            sectionCache::LoadResult::Unavailable);
  spec.cssGeneration[0] = 0;
  for (bool partial : {false, true}) {
    auto file = publisherFixture(spec, partial);
    EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header), sectionCache::LoadResult::Unavailable);
    file = publisherFixture(spec, partial);
    EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, false, resolver.verified()),
              sectionCache::LoadResult::Loaded);
    EXPECT_FALSE(header.recoveryOnly);
    EXPECT_EQ(header.partial, partial);
    resolver.changed = true;
    file = publisherFixture(spec, partial);
    EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, false, resolver.verified()),
              sectionCache::LoadResult::Rebuild);
    resolver.changed = false;
    resolver.unavailable = true;
    file = publisherFixture(spec, partial);
    EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, false, resolver.verified()),
              sectionCache::LoadResult::Unavailable);
    resolver.unavailable = false;
  }
}

TEST(SectionCacheHeader, PublisherRecoveryIsExplicitAndChecksIdentityStructure) {
  ReaderRenderSpec spec;
  spec.cssGeneration[0] = 1;
  sectionCache::Header header;
  const sectionCache::IdentityOptions recovery{sectionCache::IdentityMode::RecoveryOnly};
  auto withoutIdentity = fixture(spec, false);
  EXPECT_EQ(sectionCache::readHeader(withoutIdentity, spec, 80, 202, header, true, true, recovery),
            sectionCache::LoadResult::Loaded);
  EXPECT_TRUE(header.recoveryOnly);
  auto file = publisherFixture(spec, false);
  spec.cssGeneration[0] = 2;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, true, true, recovery), sectionCache::LoadResult::Loaded);
  EXPECT_TRUE(header.recoveryOnly);
  file = publisherFixture(spec, false);
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, true, recovery), sectionCache::LoadResult::Unavailable);
  file = publisherFixture(spec, false);
  file.data.back() ^= 1; // Digest contents need not match while recovering a source anchor.
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, true, true, recovery), sectionCache::LoadResult::Loaded);
  file = publisherFixture(spec, false);
  file.data[file.data.size() - publisherFontManifest::DIGEST_BYTES - 1] = 0xff; // no face with nonzero digest
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, true, true, recovery), sectionCache::LoadResult::Unavailable);
}

TEST(SectionCacheHeader, ColdPublisherPlanRequiresMatchingLayoutAndIsNeverDrawable) {
  ReaderRenderSpec spec;
  sectionCache::Header header;
  const sectionCache::IdentityOptions planning{sectionCache::IdentityMode::PlanOnly};
  auto file = publisherFixture(spec, false);
  ASSERT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, false, planning),
            sectionCache::LoadResult::Loaded);
  EXPECT_TRUE(header.recoveryOnly);
  EXPECT_GT(header.identityOffset, sectionCache::HEADER_SIZE);
  ASSERT_TRUE(file.seek(header.identityOffset));
  publisherFontManifest::Plan plan;
  const auto read = [](void* raw, uint8_t* bytes, size_t count) {
    return static_cast<File*>(raw)->read(bytes, count) == static_cast<int>(count);
  };
  ASSERT_EQ(publisherFontIdentity::readPlan(read, &file, header.identityLength, plan), publisherFontManifest::Result::Valid);
  EXPECT_EQ(plan.families, 1u);
  EXPECT_EQ(plan.styles[0], 1u);
  file = publisherFixture(spec, false);
  ++spec.fontId;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, false, planning), sectionCache::LoadResult::Rebuild);
  file = publisherFixture(spec, false);
  spec.cssGeneration[0] = 1;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, false, planning), sectionCache::LoadResult::Rebuild);
  file = publisherFixture(spec, false);
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, true, true, planning), sectionCache::LoadResult::Unavailable);
  file = fixture(spec, false);
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, false, planning), sectionCache::LoadResult::Unavailable);
}

TEST(SectionCacheHeader, PublisherIdentityRejectsMalformedBoundsAndReadFailures) {
  ReaderRenderSpec spec;
  IdentityResolver resolver;
  sectionCache::Header header;
  for (size_t field : {39u, 40u, 44u}) {
    auto file = publisherFixture(spec, false);
    file.data[field] ^= 0x40;
    EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, false, resolver.verified()),
              sectionCache::LoadResult::Unavailable) << field;
  }
  auto file = publisherFixture(spec, false);
  file.data.push_back(0);
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, false, resolver.verified()), sectionCache::LoadResult::Unavailable);
  file = publisherFixture(spec, false);
  file.data.resize(file.data.size() - 1);
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, false, resolver.verified()), sectionCache::LoadResult::Unavailable);
  file = publisherFixture(spec, false);
  file.failSeek = true;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, false, resolver.verified()), sectionCache::LoadResult::Unavailable);
  file = publisherFixture(spec, false);
  file.failReadAt = 1;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, false, resolver.verified()), sectionCache::LoadResult::Unavailable);
}

TEST(SectionCacheHeader, PublisherIdentityWriterStagesUntilVersionIsPublished) {
  ReaderRenderSpec spec;
  IdentityResolver resolver;
  publisherFontManifest::Collector entries;
  publisherFontManifest::Entry item{1, 0, 0, {}};
  item.digest.fill(0x5a);
  ASSERT_TRUE(entries.record(item));
  const auto old = fixture(spec, false).data;
  for (bool partial : {false, true}) {
    auto file = fixture(spec, partial);
    file.data[0] = 0;
    ASSERT_TRUE(file.seek(file.size()));
    EXPECT_EQ(sectionCache::writePublisherIdentity(file, entries, IdentityResolver::resolve, &resolver),
              publisherFontManifest::Result::Valid);
    EXPECT_EQ(file.data[0], 0);
    sectionCache::Header header;
    ASSERT_TRUE(file.seek(0));
    EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, false, resolver.verified()),
              sectionCache::LoadResult::Rebuild);
    file.data[0] = partial ? 202 : 80; // The real caller syncs and stamps this last.
    ASSERT_TRUE(file.seek(0));
    EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, false, false, resolver.verified()),
              sectionCache::LoadResult::Loaded);
    EXPECT_EQ(header.partial, partial);
    if (partial) EXPECT_EQ(header.partialBytesConsumed, 120u);
  }
  auto published = fixture(spec, false);
  ASSERT_TRUE(published.seek(published.size()));
  EXPECT_EQ(sectionCache::writePublisherIdentity(published, entries, IdentityResolver::resolve, &resolver),
            publisherFontManifest::Result::Unavailable);
  EXPECT_EQ(published.data, old);
}

TEST(SectionCacheHeader, PublisherIdentityWriterNeverStampsOnFailureOrChangedSource) {
  ReaderRenderSpec spec;
  publisherFontManifest::Collector entries;
  publisherFontManifest::Entry item{1, 0, 0, {}};
  item.digest.fill(0x5a);
  ASSERT_TRUE(entries.record(item));
  const auto previous = fixture(spec, false);
  const auto old = previous.data;
  for (int fail = 0; fail < 4; ++fail) {
    auto file = fixture(spec, false);
    file.data[0] = 0;
    file.failWriteAt = fail;
    ASSERT_TRUE(file.seek(file.size()));
    IdentityResolver resolver;
    EXPECT_EQ(sectionCache::writePublisherIdentity(file, entries, IdentityResolver::resolve, &resolver),
              publisherFontManifest::Result::Unavailable) << fail;
    EXPECT_EQ(file.data[0], 0) << fail;
    EXPECT_EQ(previous.data, old);
  }
  auto file = fixture(spec, false);
  file.data[0] = 0;
  file.writeLimit = 1;
  ASSERT_TRUE(file.seek(file.size()));
  IdentityResolver resolver;
  EXPECT_EQ(sectionCache::writePublisherIdentity(file, entries, IdentityResolver::resolve, &resolver),
            publisherFontManifest::Result::Unavailable);
  EXPECT_EQ(file.data[0], 0);
  file = fixture(spec, false);
  file.data[0] = 0;
  ASSERT_TRUE(file.seek(file.size()));
  resolver.changeAt = 2;
  EXPECT_EQ(sectionCache::writePublisherIdentity(file, entries, IdentityResolver::resolve, &resolver),
            publisherFontManifest::Result::Changed);
  EXPECT_EQ(file.data[0], 0);
  EXPECT_EQ(file.data[sectionCache::IDENTITY_HEADER_OFFSET], 0);
}

TEST(SectionCacheHeader, LegacySectionRemainsReadableForRecovery) {
  ReaderRenderSpec spec;
  auto file = fixture(spec, false);
  constexpr size_t generationOffset = sectionCache::LEGACY_HEADER_SIZE - sizeof(uint16_t) - 5 * sizeof(uint32_t);
  file.data.erase(file.data.begin() + generationOffset, file.data.begin() + generationOffset + 26);
  file.data[0] = 79;
  for (size_t i = 0; i < 5; ++i) {
    uint32_t offset = 0;
    const size_t field = sectionCache::LEGACY_HEADER_SIZE - 5 * sizeof(uint32_t) + i * sizeof(uint32_t);
    memcpy(&offset, file.data.data() + field, sizeof(offset));
    offset -= 26;
    memcpy(file.data.data() + field, &offset, sizeof(offset));
  }
  sectionCache::Header header;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 79, 203, header, true), sectionCache::LoadResult::Loaded);
  EXPECT_EQ(header.pageCount, 2);
  ASSERT_TRUE(file.seek(0));
  const sectionCache::IdentityOptions recovery{sectionCache::IdentityMode::RecoveryOnly};
  EXPECT_EQ(sectionCache::readHeader(file, spec, 79, 203, header, true, true, recovery), sectionCache::LoadResult::Loaded);
  EXPECT_TRUE(header.recoveryOnly);
}

TEST(SectionCacheHeader, PreviousLayoutVersionsAreRebuilt) {
  ReaderRenderSpec spec;
  sectionCache::Header out;
  for (const uint8_t oldVersion : {uint8_t(75), uint8_t(76), uint8_t(206), uint8_t(207)}) {
    auto file = fixture(spec, false);
    file.data[0] = oldVersion;
    EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, out), sectionCache::LoadResult::Rebuild);
  }
}

TEST(SectionCacheHeader, ShortReadsAndPartialTrailerErrorsAreUnavailable) {
  ReaderRenderSpec spec;
  sectionCache::Header out;
  for (size_t n = 0; n < sectionCache::HEADER_SIZE; ++n) {
    auto file = fixture(spec, false);
    file.limit = n;
    EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, out), sectionCache::LoadResult::Unavailable) << n;
  }
  auto file = fixture(spec, true);
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, out), sectionCache::LoadResult::Loaded);
  EXPECT_TRUE(out.partial);
  EXPECT_EQ(out.partialBytesConsumed, 120u);
  EXPECT_EQ(out.partialTotalBytes, 240u);
  file = fixture(spec, true);
  file.failSeek = true;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, out), sectionCache::LoadResult::Unavailable);
  file = fixture(spec, true);
  file.limit = sectionCache::HEADER_SIZE + sizeof(uint32_t);
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, out), sectionCache::LoadResult::Unavailable);
  file = fixture(spec, true);
  file.data.resize(60);
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, out), sectionCache::LoadResult::Unavailable);
}

TEST(SectionCacheHeader, ShortOldOrIncompleteHeaderCanBeRebuilt) {
  ReaderRenderSpec spec;
  sectionCache::Header out;
  for (uint8_t oldVersion : {uint8_t(0), uint8_t(73)}) {
    auto file = fixture(spec, false);
    file.data = {oldVersion};
    EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, out), sectionCache::LoadResult::Rebuild);
    EXPECT_EQ(file.reads, 1u);
  }
  auto current = fixture(spec, false);
  current.data.resize(1);
  EXPECT_EQ(sectionCache::readHeader(current, spec, 80, 202, out), sectionCache::LoadResult::Unavailable);
}

TEST(SectionCachePageLookup, ReadsBothHeaderOffsetsTogetherAndPositionsAtPage) {
  File file;
  file.data.resize(128);
  const uint32_t offsets[5] = {80, 88, 96, 104, 112};
  const uint32_t pagePositions[2] = {70, 72};
  const uint32_t visibleOffsets[2] = {10, 42};
  std::memcpy(file.data.data() + sectionCache::HEADER_SIZE - sizeof(offsets), offsets, sizeof(offsets));
  std::memcpy(file.data.data() + offsets[0], pagePositions, sizeof(pagePositions));
  std::memcpy(file.data.data() + offsets[4], visibleOffsets, sizeof(visibleOffsets));
  uint32_t visible = 0;
  EXPECT_TRUE(sectionCache::seekToPage(file, 1, visible));
  EXPECT_EQ(file.pos, 72u);
  EXPECT_EQ(visible, 42u);
  EXPECT_EQ(file.seeks, 4u);
  EXPECT_EQ(file.reads, 3u);
}

TEST(SectionCachePageLookup, RejectsFailedOperationsAndInvalidOffsets) {
  File valid;
  valid.data.resize(128);
  const uint32_t offsets[5] = {80, 88, 96, 104, 112};
  const uint32_t pagePosition = 70;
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

namespace {
struct ReplacementStorage {
  std::map<std::string, int> files;
  std::set<std::string> unreadable;
  int renameCalls = 0;
  int failRename = -1;
  bool failAfterCopy = false;
  bool failRemove = false;
  int absentChecks = 0;
  int pairChecks = 0;
  bool exists(const std::string& path) { return !unreadable.count(path) && files.count(path); }
  bool definitelyAbsent(const std::string& path) {
    ++absentChecks;
    return !unreadable.count(path) && !files.count(path);
  }
  bool definitelyAbsentBoth(const std::string& first, const std::string& second) {
    ++pairChecks;
    return !unreadable.count(first) && !unreadable.count(second) && !files.count(first) && !files.count(second);
  }
  bool rename(const std::string& from, const std::string& to) {
    const int call = renameCalls++;
    const bool fail = call == failRename;
    if (!files.count(from) || files.count(to) || (fail && !failAfterCopy)) return false;
    files[to] = files[from];
    if (fail) return false;  // Failure after creating a second name for the same clusters.
    files.erase(from);
    return true;
  }
  bool remove(const std::string& path) {
    if (failRemove) return false;
    return files.erase(path) == 1;
  }
  sectionCache::FileRelation relation(const std::string& a, const std::string& b) {
    if (!exists(a) || !exists(b) || files.at(a) == files.at(b)) return sectionCache::FileRelation::SameOrUnknown;
    return sectionCache::FileRelation::Different;
  }
};
}  // namespace

TEST(SectionReplacement, UnknownBackupAndTempAreNeverAdoptedOrRemoved) {
  ReplacementStorage storage;
  storage.files = {{"backup", 1}, {"temp", 2}};
  const auto before = storage.files;
  EXPECT_EQ(sectionCache::recoverBackup(storage, std::string("final"), std::string("backup")),
            sectionCache::RecoveryResult::Unavailable);
  EXPECT_FALSE(sectionCache::prepareReplacement(storage, std::string("final"), std::string("backup"),
                                                std::string("temp")));
  EXPECT_EQ(storage.files, before);
  storage.files = {{"final", 1}, {"temp", 2}};
  const auto different = storage.files;
  EXPECT_FALSE(sectionCache::prepareReplacement(storage, std::string("final"), std::string("backup"),
                                                std::string("temp")));
  EXPECT_EQ(storage.files, different);
  storage.files = {{"final", 1}};
  EXPECT_TRUE(sectionCache::prepareReplacement(storage, std::string("final"), std::string("backup"),
                                               std::string("temp")));
  storage.unreadable.insert("temp");
  EXPECT_FALSE(sectionCache::prepareReplacement(storage, std::string("final"), std::string("backup"),
                                                std::string("temp")));
}

TEST(SectionCacheSlots, PrefersCompleteThenLongerPartialWithoutDisplacingACompleteSlot) {
  const sectionCache::Header complete{7, false};
  const sectionCache::Header shorter{4, true};
  const sectionCache::Header longer{9, true};
  EXPECT_TRUE(sectionCache::preferSectionPeer(shorter, complete));
  EXPECT_TRUE(sectionCache::preferSectionPeer(shorter, longer));
  EXPECT_FALSE(sectionCache::preferSectionPeer(longer, shorter));
  EXPECT_FALSE(sectionCache::preferSectionPeer(complete, longer));
  EXPECT_FALSE(sectionCache::preferSectionPeer(longer, longer));
}

TEST(SectionCacheSlots, StampsVersionOnlyAfterSyncThenRequiresClose) {
  struct BuildFile {
    int failAt = -1;
    int operations = 0;
    uint8_t version = 0;
    bool sync() { return operations++ != failAt; }
    bool seek(size_t position) {
      EXPECT_EQ(position, 0u);
      return operations++ != failAt;
    }
    size_t write(const uint8_t* data, size_t size) {
      EXPECT_EQ(size, 1u);
      if (operations++ == failAt) return 0;
      version = *data;
      return 1;
    }
    bool close() { return operations++ != failAt; }
  };
  for (int failure = 0; failure < 4; ++failure) {
    BuildFile file{failure};
    EXPECT_FALSE(sectionCache::stampSectionSlot(file, 77));
    EXPECT_EQ(file.operations, failure + 1);
    EXPECT_EQ(file.version, failure == 3 ? 77 : 0);
  }
  BuildFile file;
  EXPECT_TRUE(sectionCache::stampSectionSlot(file, 77));
  EXPECT_EQ(file.operations, 4);
  EXPECT_EQ(file.version, 77);
}

TEST(SectionCacheHeader, RejectsTornVisibleTableAndInvalidWatermark) {
  const ReaderRenderSpec spec;
  auto finalized = fixture(spec, false);
  finalized.data.pop_back();
  sectionCache::Header header;
  EXPECT_EQ(sectionCache::readHeader(finalized, spec, 80, 202, header), sectionCache::LoadResult::Unavailable);
  auto partial = fixture(spec, true);
  partial.data[partial.data.size() - sizeof(uint32_t)] = 50;
  EXPECT_EQ(sectionCache::readHeader(partial, spec, 80, 202, header), sectionCache::LoadResult::Unavailable);
}

TEST(SectionReplacement, MissingSectionAndBackupUseOnePairedCheck) {
  ReplacementStorage storage;
  EXPECT_EQ(sectionCache::recoverBackup(storage, std::string("final"), std::string("backup")),
            sectionCache::RecoveryResult::Absent);
  EXPECT_EQ(storage.pairChecks, 1);
  EXPECT_EQ(storage.absentChecks, 0);
}

TEST(SectionVisibleText, ReadsTheRequestedOffsetWithOneHeaderRead) {
  ReaderRenderSpec spec;
  auto file = fixture(spec, false);
  const uint32_t first = 120, second = 240;
  std::memcpy(file.data.data() + sectionCache::HEADER_SIZE + 4, &first, sizeof(first));
  std::memcpy(file.data.data() + sectionCache::HEADER_SIZE + 8, &second, sizeof(second));
  uint32_t result = 999;
  EXPECT_TRUE(sectionCache::readVisibleTextOffset(file, 1, 80, 202, result));
  EXPECT_EQ(result, 240u);
  EXPECT_EQ(file.reads, 2u);
  EXPECT_EQ(file.seeks, 1u);

  file = fixture(spec, true);
  std::memcpy(file.data.data() + sectionCache::HEADER_SIZE + 4, &first, sizeof(first));
  EXPECT_TRUE(sectionCache::readVisibleTextOffset(file, 0, 80, 202, result));
  EXPECT_EQ(result, 120u);
}

TEST(SectionVisibleText, RejectsShortReadsFailedSeeksAndInvalidBounds) {
  ReaderRenderSpec spec;
  uint32_t result = 999;
  for (int failedRead : {0, 1}) {
    auto file = fixture(spec, false);
    file.failReadAt = failedRead;
    EXPECT_FALSE(sectionCache::readVisibleTextOffset(file, 0, 80, 202, result));
    EXPECT_EQ(result, 999u);
  }
  for (size_t limit : {size_t(59), size_t(63)}) {
    auto file = fixture(spec, false);
    file.limit = limit;
    EXPECT_FALSE(sectionCache::readVisibleTextOffset(file, 0, 80, 202, result));
    EXPECT_EQ(result, 999u);
  }
  auto file = fixture(spec, false);
  file.failSeek = true;
  EXPECT_FALSE(sectionCache::readVisibleTextOffset(file, 0, 80, 202, result));
  EXPECT_EQ(result, 999u);

  file = fixture(spec, false);
  const uint32_t wrapped = 0xfffffffcu;
  std::memcpy(file.data.data() + sectionCache::HEADER_SIZE - sizeof(wrapped), &wrapped, sizeof(wrapped));
  EXPECT_FALSE(sectionCache::readVisibleTextOffset(file, 1, 80, 202, result));
  EXPECT_EQ(result, 999u);
  file = fixture(spec, false);
  EXPECT_FALSE(sectionCache::readVisibleTextOffset(file, 2, 80, 202, result));
  file = fixture(spec, false);
  file.data[0] = 1;
  EXPECT_FALSE(sectionCache::readVisibleTextOffset(file, 0, 80, 202, result));
}

TEST(SectionAnchorMap, MatchesLongAndDuplicateAnchorsWithoutAllocatingTheKey) {
  File file;
  const std::string longAnchor(180, 'x');
  for (const auto& [key, page] :
       std::vector<std::pair<std::string, uint16_t>>{{"first", 1}, {longAnchor, 2}, {longAnchor, 3}, {"last", 4}}) {
    append(file.data, static_cast<uint32_t>(key.size()));
    file.data.insert(file.data.end(), key.begin(), key.end());
    append(file.data, page);
  }
  const auto longResult = sectionCache::findAnchorInMap(file, file.size(), 4, 5, longAnchor);
  EXPECT_EQ(longResult.status, sectionCache::AnchorStatus::Found);
  EXPECT_EQ(longResult.page, 2);
  file.pos = 0;
  const auto missing = sectionCache::findAnchorInMap(file, file.size(), 4, 5, "absent");
  EXPECT_EQ(missing.status, sectionCache::AnchorStatus::NotFound);
}

TEST(SectionAnchorMap, RejectsTruncatedRecordsBadPagesAndReadFailures) {
  File original;
  append(original.data, uint32_t(3));
  original.data.insert(original.data.end(), {'k', 'e', 'y'});
  append(original.data, uint16_t(1));
  for (size_t end = 0; end < original.size(); ++end) {
    auto file = original;
    EXPECT_EQ(sectionCache::findAnchorInMap(file, end, 1, 2, "key").status, sectionCache::AnchorStatus::Unavailable);
  }
  for (int read = 0; read < 3; ++read) {
    auto file = original;
    file.failReadAt = read;
    EXPECT_EQ(sectionCache::findAnchorInMap(file, file.size(), 1, 2, "key").status,
              sectionCache::AnchorStatus::Unavailable);
  }
  auto file = original;
  EXPECT_EQ(sectionCache::findAnchorInMap(file, file.size(), 1, 1, "key").status,
            sectionCache::AnchorStatus::Unavailable);
  file = original;
  const uint32_t huge = 0xffffffffu;
  std::memcpy(file.data.data(), &huge, sizeof(huge));
  EXPECT_EQ(sectionCache::findAnchorInMap(file, file.size(), 1, 2, "key").status,
            sectionCache::AnchorStatus::Unavailable);
}

TEST(SectionAnchorMap, SkipsNonmatchingLongKeysAndInvalidUnrelatedPages) {
  File file;
  append(file.data, uint32_t(128));
  file.data.insert(file.data.end(), 128, 'x');
  append(file.data, uint16_t(99));
  append(file.data, uint32_t(3));
  file.data.insert(file.data.end(), {'k', 'e', 'y'});
  append(file.data, uint16_t(1));
  auto failedSeek = file;
  failedSeek.failSeek = true;
  EXPECT_EQ(sectionCache::findAnchorInMap(failedSeek, failedSeek.size(), 2, 2, "key").status,
            sectionCache::AnchorStatus::Unavailable);
  const auto result = sectionCache::findAnchorInMap(file, file.size(), 2, 2, "key");
  EXPECT_EQ(result.status, sectionCache::AnchorStatus::Found);
  EXPECT_EQ(result.page, 1);
  EXPECT_EQ(file.seeks, 1u);

  File sameLength;
  append(sameLength.data, uint32_t(192));
  sameLength.data.insert(sameLength.data.end(), 192, 'x');
  append(sameLength.data, uint16_t(1));
  const auto mismatch = sectionCache::findAnchorInMap(sameLength, sameLength.size(), 1, 2, std::string(192, 'y'));
  EXPECT_EQ(mismatch.status, sectionCache::AnchorStatus::NotFound);
  EXPECT_EQ(sameLength.seeks, 1u);
}
