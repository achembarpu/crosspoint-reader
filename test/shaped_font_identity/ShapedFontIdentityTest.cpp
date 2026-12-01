#include <gtest/gtest.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>
#include <vector>

#include "SectionCacheHeader.h"
#include "ShapedFontIdentity.h"
#include "ShapedFontManifest.h"

namespace {
bool failManifestAllocation = false;
}
void* operator new[](size_t size, const std::nothrow_t&) noexcept {
  if (failManifestAllocation) {
    failManifestAllocation = false;
    return nullptr;
  }
  try {
    return ::operator new[](size);
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}
void operator delete[](void* ptr, const std::nothrow_t&) noexcept { ::operator delete[](ptr); }

namespace {
struct Source {
  std::vector<uint8_t> bytes;
  size_t reads = 0;
  size_t failRead = SIZE_MAX;
};
bool readMemory(void* context, uint64_t offset, uint8_t* out, size_t count) {
  auto& source = *static_cast<Source*>(context);
  if (source.reads++ == source.failRead || offset > source.bytes.size() || count > source.bytes.size() - offset)
    return false;
  std::memcpy(out, source.bytes.data() + offset, count);
  return true;
}
}  // namespace

TEST(ShapedFontIdentity, MatchesSha256KnownVector) {
  Source source{{'a', 'b', 'c'}};
  shapedFontIdentity::Digest digest{};
  ASSERT_TRUE(shapedFontIdentity::calculate(readMemory, &source, source.bytes.size(), digest));
  const shapedFontIdentity::Digest expected = {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40,
                                               0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17,
                                               0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
  EXPECT_EQ(digest, expected);
}

TEST(ShapedFontIdentity, SameSizedReplacementChangesIdentity) {
  Source first{std::vector<uint8_t>(4097, 0x52)};
  Source second = first;
  second.bytes[2048] ^= 0x01;
  shapedFontIdentity::Digest before{}, after{};
  ASSERT_TRUE(shapedFontIdentity::calculate(readMemory, &first, first.bytes.size(), before));
  ASSERT_TRUE(shapedFontIdentity::calculate(readMemory, &second, second.bytes.size(), after));
  EXPECT_NE(before, after);
}

TEST(ShapedFontIdentity, ReadFailureDoesNotPublishPartialIdentity) {
  Source source{std::vector<uint8_t>(1000, 0x27)};
  source.failRead = 2;
  shapedFontIdentity::Digest digest;
  digest.fill(0xa5);
  const auto original = digest;
  EXPECT_FALSE(shapedFontIdentity::calculate(readMemory, &source, source.bytes.size(), digest));
  EXPECT_EQ(digest, original);
  source.reads = 0;
  source.failRead = SIZE_MAX;
  EXPECT_TRUE(shapedFontIdentity::calculate(readMemory, &source, source.bytes.size(), digest));
  EXPECT_NE(digest, original);
}

TEST(ShapedFontIdentity, SameSizeAndTimestampFileReplacementChangesIdentity) {
  auto pattern = (std::filesystem::temp_directory_path() / "shape-identity-XXXXXX").string();
  std::vector<char> directory(pattern.begin(), pattern.end());
  directory.push_back('\0');
  ASSERT_NE(mkdtemp(directory.data()), nullptr);
  const auto path = std::filesystem::path(directory.data()) / "font.bin";
  const auto cleanup = [&] { std::filesystem::remove_all(directory.data()); };
  const std::vector<uint8_t> original(4097, 0x52);
  {
    FILE* file = std::fopen(path.c_str(), "wb");
    ASSERT_NE(file, nullptr);
    ASSERT_EQ(std::fwrite(original.data(), 1, original.size(), file), original.size());
    ASSERT_EQ(std::fclose(file), 0);
  }
  const auto originalTime = std::filesystem::last_write_time(path);
  const auto readFile = [](void* context, uint64_t offset, uint8_t* out, size_t count) {
    FILE* file = static_cast<FILE*>(context);
    return offset <= LONG_MAX && std::fseek(file, static_cast<long>(offset), SEEK_SET) == 0 &&
           std::fread(out, 1, count, file) == count;
  };
  shapedFontIdentity::Digest before{}, after{};
  FILE* file = std::fopen(path.c_str(), "rb");
  ASSERT_NE(file, nullptr);
  ASSERT_TRUE(shapedFontIdentity::calculate(readFile, file, original.size(), before));
  ASSERT_EQ(std::fclose(file), 0);
  file = std::fopen(path.c_str(), "r+b");
  ASSERT_NE(file, nullptr);
  ASSERT_EQ(std::fseek(file, 2048, SEEK_SET), 0);
  ASSERT_EQ(std::fputc(0x53, file), 0x53);
  ASSERT_EQ(std::fclose(file), 0);
  std::filesystem::last_write_time(path, originalTime);
  EXPECT_EQ(std::filesystem::file_size(path), original.size());
  EXPECT_EQ(std::filesystem::last_write_time(path), originalTime);
  file = std::fopen(path.c_str(), "rb");
  ASSERT_NE(file, nullptr);
  ASSERT_TRUE(shapedFontIdentity::calculate(readFile, file, original.size(), after));
  ASSERT_EQ(std::fclose(file), 0);
  EXPECT_NE(before, after);
  cleanup();
}

namespace {
struct Manifest {
  std::vector<uint8_t> bytes;
  std::vector<shapedFontManifest::Entry> current;
  bool failRead = false;
  bool failResolve = false;
  size_t failResolveAt = SIZE_MAX;
  size_t resolutions = 0;
};
bool readManifest(void* context, uint64_t offset, uint8_t* out, size_t count) {
  auto& m = *static_cast<Manifest*>(context);
  if (m.failRead || offset > m.bytes.size() || count > m.bytes.size() - offset) return false;
  std::memcpy(out, m.bytes.data() + offset, count);
  return true;
}
shapedFontManifest::ResolveResult resolveManifest(void* context, int32_t id, uint8_t style,
                                                  shapedFontIdentity::Digest& out) {
  auto& m = *static_cast<Manifest*>(context);
  ++m.resolutions;
  if (m.failResolve || m.resolutions == m.failResolveAt) return shapedFontManifest::ResolveResult::Unavailable;
  for (const auto& entry : m.current) {
    if (entry.fontId == id && entry.style == style) {
      out = entry.digest;
      return shapedFontManifest::ResolveResult::Available;
    }
  }
  return shapedFontManifest::ResolveResult::Unavailable;
}
void addEntry(Manifest& m, const shapedFontManifest::Entry& entry) {
  uint8_t bytes[shapedFontManifest::ENTRY_BYTES];
  ASSERT_TRUE(shapedFontManifest::encode(entry, bytes));
  m.bytes.insert(m.bytes.end(), bytes, bytes + sizeof(bytes));
  m.current.push_back(entry);
}
shapedFontManifest::Result validateManifest(Manifest& m) {
  return shapedFontManifest::validate(readManifest, &m, 0, m.bytes.size(), resolveManifest, &m);
}
}  // namespace

TEST(ShapedFontManifest, ChecksEverySelectedFaceAndDetectsReplacement) {
  Manifest manifest{{shapedFontManifest::VERSION, 2, 0}};
  shapedFontManifest::Entry first{-4, 0, {}}, second{7, 1, {}};
  first.digest.fill(0x12);
  second.digest.fill(0x34);
  addEntry(manifest, first);
  addEntry(manifest, second);
  EXPECT_EQ(validateManifest(manifest), shapedFontManifest::Result::Valid);
  EXPECT_EQ(manifest.resolutions, 2u);
  manifest.current[1].digest[31] ^= 1;
  EXPECT_EQ(validateManifest(manifest), shapedFontManifest::Result::Changed);
  manifest.failResolve = true;
  EXPECT_EQ(validateManifest(manifest), shapedFontManifest::Result::Unavailable);
}

TEST(ShapedFontManifest, RejectsMalformedOrUnreadableRecords) {
  Manifest manifest{{shapedFontManifest::VERSION, 2, 0}};
  shapedFontManifest::Entry first{1, 0, {}}, second{1, 1, {}};
  addEntry(manifest, first);
  addEntry(manifest, second);
  EXPECT_EQ(validateManifest(manifest), shapedFontManifest::Result::Valid);
  manifest.bytes[shapedFontManifest::HEADER_BYTES + shapedFontManifest::ENTRY_BYTES + 4] = 0;
  EXPECT_EQ(validateManifest(manifest), shapedFontManifest::Result::Invalid);  // duplicate locator
  manifest.bytes.pop_back();
  EXPECT_EQ(validateManifest(manifest), shapedFontManifest::Result::Invalid);
  manifest.failRead = true;
  EXPECT_EQ(validateManifest(manifest), shapedFontManifest::Result::Unavailable);
}

TEST(ShapedFontManifest, UnreadableFaceTakesPrecedenceOverEarlierMismatch) {
  Manifest manifest{{shapedFontManifest::VERSION, 2, 0}};
  shapedFontManifest::Entry first{1, 0, {}}, second{2, 0, {}};
  addEntry(manifest, first);
  addEntry(manifest, second);
  manifest.current[0].digest[0] = 1;
  manifest.failResolveAt = 2;
  EXPECT_EQ(validateManifest(manifest), shapedFontManifest::Result::Unavailable);
}

TEST(ShapedFontManifest, RejectsCountAndOffsetOverflow) {
  Manifest manifest{{shapedFontManifest::VERSION, 1, 1}};  // 257 faces
  EXPECT_EQ(validateManifest(manifest), shapedFontManifest::Result::Invalid);
  EXPECT_EQ(shapedFontManifest::validate(readManifest, &manifest, UINT64_MAX - 1, 3, resolveManifest, &manifest),
            shapedFontManifest::Result::Invalid);
}

TEST(ShapedFontManifest, SameMetadataReplacementInvalidatesAndUnreadableSourceBlocks) {
  auto pattern = (std::filesystem::temp_directory_path() / "shape-manifest-XXXXXX").string();
  std::vector<char> directory(pattern.begin(), pattern.end());
  directory.push_back('\0');
  ASSERT_NE(mkdtemp(directory.data()), nullptr);
  const auto path = std::filesystem::path(directory.data()) / "font.bin";
  const std::vector<uint8_t> original(4097, 0x52);
  {
    FILE* file = std::fopen(path.c_str(), "wb");
    ASSERT_NE(file, nullptr);
    ASSERT_EQ(std::fwrite(original.data(), 1, original.size(), file), original.size());
    ASSERT_EQ(std::fclose(file), 0);
  }
  const auto originalTime = std::filesystem::last_write_time(path);
  const auto readFile = [](void* context, uint64_t offset, uint8_t* out, size_t count) {
    FILE* file = static_cast<FILE*>(context);
    return offset <= LONG_MAX && std::fseek(file, static_cast<long>(offset), SEEK_SET) == 0 &&
           std::fread(out, 1, count, file) == count;
  };
  const auto resolve = [](void* context, int32_t id, uint8_t style, shapedFontIdentity::Digest& out) {
    if (id != 42 || style != 0) return shapedFontManifest::ResolveResult::Unavailable;
    auto* filename = static_cast<const std::filesystem::path*>(context);
    FILE* file = std::fopen(filename->c_str(), "rb");
    if (!file) return shapedFontManifest::ResolveResult::Unavailable;
    const auto read = [](void* ctx, uint64_t offset, uint8_t* bytes, size_t count) {
      FILE* in = static_cast<FILE*>(ctx);
      return offset <= LONG_MAX && std::fseek(in, static_cast<long>(offset), SEEK_SET) == 0 &&
             std::fread(bytes, 1, count, in) == count;
    };
    const bool ok = shapedFontIdentity::calculate(read, file, 4097, out);
    std::fclose(file);
    return ok ? shapedFontManifest::ResolveResult::Available : shapedFontManifest::ResolveResult::Unavailable;
  };
  FILE* file = std::fopen(path.c_str(), "rb");
  ASSERT_NE(file, nullptr);
  shapedFontManifest::Entry saved{42, 0, {}};
  ASSERT_TRUE(shapedFontIdentity::calculate(readFile, file, original.size(), saved.digest));
  ASSERT_EQ(std::fclose(file), 0);
  Manifest manifest{{shapedFontManifest::VERSION, 1, 0}};
  addEntry(manifest, saved);
  const auto validate = [&] {
    return shapedFontManifest::validate(readManifest, &manifest, 0, manifest.bytes.size(), resolve,
                                        const_cast<std::filesystem::path*>(&path));
  };
  EXPECT_EQ(validate(), shapedFontManifest::Result::Valid);
  file = std::fopen(path.c_str(), "r+b");
  ASSERT_NE(file, nullptr);
  ASSERT_EQ(std::fseek(file, 2048, SEEK_SET), 0);
  ASSERT_EQ(std::fputc(0x53, file), 0x53);
  ASSERT_EQ(std::fclose(file), 0);
  std::filesystem::last_write_time(path, originalTime);
  EXPECT_EQ(std::filesystem::file_size(path), original.size());
  EXPECT_EQ(std::filesystem::last_write_time(path), originalTime);
  EXPECT_EQ(validate(), shapedFontManifest::Result::Changed);
  std::filesystem::remove(path);
  EXPECT_EQ(validate(), shapedFontManifest::Result::Unavailable);
  std::filesystem::remove_all(directory.data());
}

TEST(ShapedFontManifest, CollectorRecordsBeforeUseAndChecksBeforePublication) {
  Manifest source;
  shapedFontManifest::Entry a{7, 1, {}}, b{-4, 0, {}};
  a.digest[0] = 2;
  b.digest[0] = 3;
  source.current = {a, b};
  shapedFontManifest::Collector collector;
  EXPECT_EQ(collector.size(), 0);
  ASSERT_TRUE(collector.record(7, 1, resolveManifest, &source));
  ASSERT_TRUE(collector.record(-4, 0, resolveManifest, &source));
  ASSERT_TRUE(collector.record(7, 1, resolveManifest, &source));
  EXPECT_EQ(source.resolutions, 2u);
  ASSERT_EQ(collector.size(), 2);
  EXPECT_EQ(collector[0].fontId, -4);
  EXPECT_EQ(collector[1].fontId, 7);
  EXPECT_EQ(collector.verify(resolveManifest, &source), shapedFontManifest::Result::Valid);
  source.current[0].digest[0] ^= 1;
  EXPECT_EQ(collector.verify(resolveManifest, &source), shapedFontManifest::Result::Changed);
  source.failResolve = true;
  EXPECT_EQ(collector.verify(resolveManifest, &source), shapedFontManifest::Result::Unavailable);
}

TEST(ShapedFontManifest, FailedCollectionCannotPublishOrResume) {
  Manifest source;
  source.current.push_back({1, 0, {}});
  shapedFontManifest::Collector allocationFailure;
  failManifestAllocation = true;
  EXPECT_FALSE(allocationFailure.record(1, 0, resolveManifest, &source));
  EXPECT_TRUE(allocationFailure.failed());
  EXPECT_FALSE(allocationFailure.record(1, 0, resolveManifest, &source));
  EXPECT_EQ(allocationFailure.verify(resolveManifest, &source), shapedFontManifest::Result::Unavailable);
  shapedFontManifest::Collector unavailable;
  source.failResolve = true;
  EXPECT_FALSE(unavailable.record(1, 0, resolveManifest, &source));
  EXPECT_TRUE(unavailable.failed());
  EXPECT_EQ(unavailable.size(), 0);
}

TEST(ShapedFontManifest, CollectorHasBoundedFaceCount) {
  const auto resolve = [](void*, int32_t, uint8_t, shapedFontIdentity::Digest& out) {
    out.fill(1);
    return shapedFontManifest::ResolveResult::Available;
  };
  shapedFontManifest::Collector collector;
  for (int id = 1; id <= shapedFontManifest::MAX_FACES; ++id) ASSERT_TRUE(collector.record(id, 0, resolve, nullptr));
  EXPECT_FALSE(collector.record(shapedFontManifest::MAX_FACES + 1, 0, resolve, nullptr));
  EXPECT_EQ(collector.size(), shapedFontManifest::MAX_FACES);
  EXPECT_EQ(collector.verify(resolve, nullptr), shapedFontManifest::Result::Unavailable);
}

TEST(ShapedFontManifest, CollectorWritesAValidatedManifestAndReportsShortWrites) {
  Manifest source;
  source.current = {{7, 1, {}}, {-4, 0, {}}};
  source.current[0].digest[0] = 2;
  source.current[1].digest[0] = 3;
  shapedFontManifest::Collector collector;
  ASSERT_TRUE(collector.record(7, 1, resolveManifest, &source));
  ASSERT_TRUE(collector.record(-4, 0, resolveManifest, &source));
  struct Sink {
    std::vector<uint8_t> bytes;
    int calls = 0;
    int failAt = -1;
  };
  const auto write = [](void* context, const uint8_t* data, size_t count) {
    auto& sink = *static_cast<Sink*>(context);
    if (sink.calls++ == sink.failAt) return false;
    sink.bytes.insert(sink.bytes.end(), data, data + count);
    return true;
  };
  Sink sink;
  ASSERT_TRUE(shapedFontManifest::write(collector, write, &sink));
  source.bytes = sink.bytes;
  EXPECT_EQ(validateManifest(source), shapedFontManifest::Result::Valid);
  for (int i = 0; i < 3; ++i) {
    Sink partial;
    partial.failAt = i;
    EXPECT_FALSE(shapedFontManifest::write(collector, write, &partial));
  }
  shapedFontManifest::Collector empty;
  Sink untouched;
  EXPECT_FALSE(shapedFontManifest::write(empty, write, &untouched));
  EXPECT_TRUE(untouched.bytes.empty());
}

TEST(ShapedFontManifest, SectionHeaderChecksRealManifestBeforeExposingCachedPages) {
  struct File {
    std::vector<uint8_t> bytes;
    size_t cursor = 0;
    int read(void* output, size_t count) {
      if (cursor > bytes.size() || count > bytes.size() - cursor) return -1;
      memcpy(output, bytes.data() + cursor, count);
      cursor += count;
      return count;
    }
    bool seek(size_t at) {
      if (at > bytes.size()) return false;
      cursor = at;
      return true;
    }
    size_t size() const { return bytes.size(); }
  } file;
  const auto append = [&](const auto& value) {
    const auto* p = reinterpret_cast<const uint8_t*>(&value);
    file.bytes.insert(file.bytes.end(), p, p + sizeof(value));
  };
  ReaderRenderSpec spec;
  const uint32_t lut = sectionCache::HEADER_SIZE, anchors = lut + 4, paragraphs = anchors + 2,
                 listItems = paragraphs + 4, visible = listItems + 2, manifestOffset = visible + 4,
                 manifestLength = shapedFontManifest::HEADER_BYTES + shapedFontManifest::ENTRY_BYTES;
  append(uint8_t(80));
  append(spec.fontId);
  append(spec.lineCompression);
  append(spec.extraParagraphSpacing);
  append(spec.paragraphIndentSpaces);
  append(spec.paragraphAlignment);
  append(spec.viewportWidth);
  append(spec.viewportHeight);
  append(spec.hyphenationEnabled);
  append(spec.embeddedStyle);
  append(spec.imageRendering);
  append(spec.focusReadingEnabled);
  append(spec.characterSpacing);
  append(spec.wordSpacingPercent);
  append(spec.cssGeneration);
  append(READER_LAYOUT_REVISION);
  append(sectionCache::HAS_SHAPED_MANIFEST);
  append(manifestOffset);
  append(manifestLength);
  append(uint16_t(1));
  append(lut);
  append(anchors);
  append(paragraphs);
  append(listItems);
  append(visible);
  ASSERT_EQ(file.bytes.size(), sectionCache::HEADER_SIZE);
  file.bytes.resize(manifestOffset);
  Manifest source;
  source.current.push_back({42, 0, {}});
  source.current[0].digest[0] = 77;
  shapedFontManifest::Collector collector;
  ASSERT_TRUE(collector.record(42, 0, resolveManifest, &source));
  const auto write = [](void* context, const uint8_t* bytes, size_t count) {
    auto& output = *static_cast<File*>(context);
    output.bytes.insert(output.bytes.end(), bytes, bytes + count);
    return true;
  };
  ASSERT_TRUE(shapedFontManifest::write(collector, write, &file));
  const auto validate = [](File& input, uint32_t offset, uint32_t length, void* context) {
    const auto read = [](void* fileContext, uint64_t position, uint8_t* out, size_t count) {
      auto& f = *static_cast<File*>(fileContext);
      return position <= SIZE_MAX && f.seek(position) && f.read(out, count) == static_cast<int>(count);
    };
    switch (shapedFontManifest::validate(read, &input, offset, length, resolveManifest, context)) {
      case shapedFontManifest::Result::Valid:
        return sectionCache::LoadResult::Loaded;
      case shapedFontManifest::Result::Changed:
        return sectionCache::LoadResult::Rebuild;
      default:
        return sectionCache::LoadResult::Unavailable;
    }
  };
  sectionCache::Header header;
  ASSERT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, true, false, +validate, &source),
            sectionCache::LoadResult::Loaded);
  source.current[0].digest[0] ^= 1;
  file.cursor = 0;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, true, false, +validate, &source),
            sectionCache::LoadResult::Rebuild);
  source.failResolve = true;
  file.cursor = 0;
  EXPECT_EQ(sectionCache::readHeader(file, spec, 80, 202, header, true, false, +validate, &source),
            sectionCache::LoadResult::Unavailable);
}

TEST(ShapedFontManifest, RecoveryChecksStructureWithoutTrustingOrOpeningFont) {
  Manifest manifest{{shapedFontManifest::VERSION, 2, 0}};
  addEntry(manifest, {1, 0, {}});
  addEntry(manifest, {2, 0, {}});
  manifest.failResolve = true;
  EXPECT_EQ(shapedFontManifest::inspectForRecovery(readManifest, &manifest, 0, manifest.bytes.size()),
            shapedFontManifest::Result::Valid);
  EXPECT_EQ(manifest.resolutions, 0u);
  manifest.bytes[shapedFontManifest::HEADER_BYTES + shapedFontManifest::ENTRY_BYTES] = 1;
  EXPECT_EQ(shapedFontManifest::inspectForRecovery(readManifest, &manifest, 0, manifest.bytes.size()),
            shapedFontManifest::Result::Invalid);
  manifest.failRead = true;
  EXPECT_EQ(shapedFontManifest::inspectForRecovery(readManifest, &manifest, 0, manifest.bytes.size()),
            shapedFontManifest::Result::Unavailable);
}

TEST(ShapedFontManifest, ChangedResolutionDoesNotHideAnUnavailableFace) {
  Manifest manifest{{shapedFontManifest::VERSION, 2, 0}};
  addEntry(manifest, {1, 0, {}});
  addEntry(manifest, {2, 0, {}});
  const auto resolve = [](void* context, int32_t id, uint8_t, shapedFontIdentity::Digest&) {
    const bool failSecond = *static_cast<bool*>(context);
    if (id == 1) return shapedFontManifest::ResolveResult::Changed;
    return failSecond ? shapedFontManifest::ResolveResult::Unavailable : shapedFontManifest::ResolveResult::Available;
  };
  bool unavailable = false;
  EXPECT_EQ(shapedFontManifest::validate(readManifest, &manifest, 0, manifest.bytes.size(), resolve, &unavailable),
            shapedFontManifest::Result::Changed);
  unavailable = true;
  EXPECT_EQ(shapedFontManifest::validate(readManifest, &manifest, 0, manifest.bytes.size(), resolve, &unavailable),
            shapedFontManifest::Result::Unavailable);
}

TEST(ShapedFontManifest, RefreshRejectsAnEvictedFaceThatWasReplacedOrIsUnavailable) {
  Manifest source;
  shapedFontManifest::Entry primary{41, 0, {}}, fallback{42, 1, {}};
  primary.digest.fill(1);
  fallback.digest.fill(2);
  source.current = {primary, fallback};
  shapedFontManifest::Collector collector;
  ASSERT_TRUE(collector.refresh(41, 0, resolveManifest, &source));
  ASSERT_TRUE(collector.refresh(42, 1, resolveManifest, &source));
  EXPECT_TRUE(collector.contains(41, 0));
  EXPECT_TRUE(collector.contains(42, 1));
  EXPECT_FALSE(collector.contains(42, 0));
  EXPECT_TRUE(collector.refresh(42, 1, resolveManifest, &source));
  source.current[1].digest[0] ^= 1;
  EXPECT_FALSE(collector.refresh(42, 1, resolveManifest, &source));
  EXPECT_TRUE(collector.failed());
  EXPECT_FALSE(collector.contains(41, 0));
  EXPECT_FALSE(collector.refresh(41, 0, resolveManifest, &source));

  shapedFontManifest::Collector unavailable;
  source.current[1] = fallback;
  ASSERT_TRUE(unavailable.refresh(42, 1, resolveManifest, &source));
  source.current.pop_back();
  EXPECT_FALSE(unavailable.refresh(42, 1, resolveManifest, &source));
  EXPECT_TRUE(unavailable.failed());
}

TEST(ShapedFontManifest, RequiresEveryPageFaceAndItsExactDigest) {
  Manifest manifest{{shapedFontManifest::VERSION, 2, 0}};
  shapedFontManifest::Entry primary{41, 0, {}}, fallback{42, 1, {}};
  primary.digest.fill(1);
  fallback.digest.fill(2);
  addEntry(manifest, primary);
  addEntry(manifest, fallback);
  manifest.current = {primary, fallback};
  shapedFontManifest::Collector required;
  ASSERT_TRUE(required.record(42, 1, resolveManifest, &manifest));
  const auto validate = [&] {
    return shapedFontManifest::validateRequiredFaces(readManifest, &manifest, 0, manifest.bytes.size(), required);
  };
  EXPECT_EQ(validate(), shapedFontManifest::Result::Valid);
  manifest.bytes.back() ^= 1;
  EXPECT_EQ(validate(), shapedFontManifest::Result::Changed);
  manifest.bytes.back() ^= 1;
  manifest.bytes.resize(shapedFontManifest::HEADER_BYTES + shapedFontManifest::ENTRY_BYTES);
  manifest.bytes[1] = 1;
  EXPECT_EQ(validate(), shapedFontManifest::Result::Invalid);
  manifest.failRead = true;
  EXPECT_EQ(validate(), shapedFontManifest::Result::Unavailable);
}

TEST(ShapedFontManifest, PublicationRechecksIdentityAfterWritingAndReportsFailures) {
  Manifest source;
  shapedFontManifest::Entry face{41, 0, {}};
  face.digest.fill(1);
  source.current.push_back(face);
  shapedFontManifest::Collector entries;
  ASSERT_TRUE(entries.record(41, 0, resolveManifest, &source));
  struct Sink { Manifest* source; bool fail = false; bool change = false; std::vector<uint8_t> bytes; } sink{&source};
  const auto write = [](void* context, const uint8_t* bytes, size_t count) {
    auto& sink = *static_cast<Sink*>(context);
    if (sink.fail) return false;
    sink.bytes.insert(sink.bytes.end(), bytes, bytes + count);
    if (sink.change) sink.source->current[0].digest[0] ^= 1;
    sink.change = false;
    return true;
  };
  const auto publish = [&] {
    return shapedFontManifest::writeVerified(entries, resolveManifest, &source, write, &sink);
  };
  EXPECT_EQ(publish(), shapedFontManifest::Result::Valid);
  sink.bytes.clear(); sink.change = true;
  EXPECT_EQ(publish(), shapedFontManifest::Result::Changed);
  EXPECT_FALSE(sink.bytes.empty()); // Caller must discard these unpublished bytes.
  source.current[0] = face; sink.fail = true;
  EXPECT_EQ(publish(), shapedFontManifest::Result::Unavailable);
  sink.fail = false; source.failResolve = true;
  EXPECT_EQ(publish(), shapedFontManifest::Result::Unavailable);
}

TEST(ShapedFontManifest, InProgressSectionCoversOnlyMatchingPreparedFaces) {
  Manifest source;
  shapedFontManifest::Entry primary{41, 0, {}}, fallback{42, 1, {}};
  primary.digest.fill(1); fallback.digest.fill(2);
  source.current = {primary, fallback};
  shapedFontManifest::Collector build, page;
  ASSERT_TRUE(build.record(41, 0, resolveManifest, &source));
  ASSERT_TRUE(page.record(42, 1, resolveManifest, &source));
  EXPECT_FALSE(build.covers(page));
  ASSERT_TRUE(build.record(42, 1, resolveManifest, &source));
  EXPECT_TRUE(build.covers(page));
  source.current[1].digest[0] ^= 1;
  shapedFontManifest::Collector changedPage;
  ASSERT_TRUE(changedPage.record(42, 1, resolveManifest, &source));
  EXPECT_FALSE(build.covers(changedPage));
}
