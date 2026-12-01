#include <HalStorage.h>
#include <ZipFile.h>
#include <PublisherFontBatch.h>
#include <PublisherFontSelection.h>
#include <esp_heap_caps.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <new>
#include <string>
#include <vector>

#include "Epub/StreamContentIdentity.h"

namespace {
bool failNextProbeAllocation = false;
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
  if (failNextProbeAllocation) { failNextProbeAllocation = false; return nullptr; }
  return std::malloc(size);
}
void operator delete(void* ptr, const std::nothrow_t&) noexcept { std::free(ptr); }

namespace {

constexpr uint16_t METHOD_STORED = 0;
constexpr uint16_t METHOD_DEFLATED = 8;

uint32_t testCrc(uint32_t crc, const uint8_t* data, uint32_t size) {
  crc = ~crc;
  for (uint32_t i = 0; i < size; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}

TEST(StreamContentIdentity, HashesPlaintextChunksAndPreservesOutputsOnFailure) {
  struct FakeDecryptor {
    bool fail = false;
    bool decryptToSink(const std::string&, bool (*sink)(void*, const uint8_t*, size_t), void* context) {
      const auto* first = reinterpret_cast<const uint8_t*>("1234");
      const auto* second = reinterpret_cast<const uint8_t*>("56789");
      return sink(context, first, 4) && sink(context, second, 5) && !fail;
    }
  } decryptor;
  uint32_t crc = 17, size = 19;
  int yields = 0;
  ASSERT_TRUE(stream_content_identity::read(
      decryptor, "chapter", crc, size, testCrc, [](void* context) { ++*static_cast<int*>(context); }, &yields));
  EXPECT_EQ(crc, 0xcbf43926u);
  EXPECT_EQ(size, 9u);
  EXPECT_EQ(yields, 2);
  decryptor.fail = true;
  crc = 17;
  size = 19;
  EXPECT_FALSE(stream_content_identity::read(decryptor, "chapter", crc, size, testCrc));
  EXPECT_EQ(crc, 17u);
  EXPECT_EQ(size, 19u);
}

// "Hello from the deflated entry. " repeated four times, raw deflate (no zlib header).
const std::string DEFLATED_TEXT = [] {
  std::string text;
  for (int i = 0; i < 4; i++) text += "Hello from the deflated entry. ";
  return text;
}();
const std::vector<uint8_t> DEFLATED_BYTES = {0xf3, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0x48, 0x2b, 0xca, 0xcf, 0x55, 0x28,
                                             0xc9, 0x48, 0x55, 0x48, 0x49, 0x4d, 0xcb, 0x49, 0x2c, 0x49, 0x4d, 0x51,
                                             0x48, 0xcd, 0x2b, 0x29, 0xaa, 0xd4, 0x53, 0xf0, 0xa0, 0xa5, 0x34, 0x00};

void putLe16(std::vector<uint8_t>& out, uint16_t value) {
  out.push_back(static_cast<uint8_t>(value));
  out.push_back(static_cast<uint8_t>(value >> 8));
}

void putLe32(std::vector<uint8_t>& out, uint32_t value) {
  putLe16(out, static_cast<uint16_t>(value));
  putLe16(out, static_cast<uint16_t>(value >> 16));
}

void putBytes(std::vector<uint8_t>& out, const std::string& bytes) {
  out.insert(out.end(), bytes.begin(), bytes.end());
}

// Minimal zip writer: local headers, central directory, end of central directory.
class ZipBuilder {
 public:
  ZipBuilder& withDigitalSignature(const std::string& value) {
    digitalSignature = value;
    hasDigitalSignature = true;
    return *this;
  }
  ZipBuilder& addStored(const std::string& name, const std::string& content, const std::string& extra = "",
                        const std::string& comment = "") {
    entries.push_back({name, std::vector<uint8_t>(content.begin(), content.end()),
                       static_cast<uint32_t>(content.size()), METHOD_STORED, extra, comment, 0});
    return *this;
  }

  ZipBuilder& addDeflated(const std::string& name, const std::vector<uint8_t>& raw, uint32_t uncompressedSize) {
    entries.push_back({name, raw, uncompressedSize, METHOD_DEFLATED, "", "", 0});
    return *this;
  }

  std::vector<uint8_t> build() {
    std::vector<uint8_t> out;
    for (auto& entry : entries) {
      entry.localOffset = static_cast<uint32_t>(out.size());
      putLe32(out, 0x04034b50);
      putLe16(out, 20);  // version needed
      putLe16(out, 0);   // flags
      putLe16(out, entry.method);
      putLe32(out, 0);  // time + date
      putLe32(out, 0);  // crc, not checked by the reader
      putLe32(out, static_cast<uint32_t>(entry.data.size()));
      putLe32(out, entry.uncompressedSize);
      putLe16(out, static_cast<uint16_t>(entry.name.size()));
      putLe16(out, static_cast<uint16_t>(entry.extra.size()));
      putBytes(out, entry.name);
      putBytes(out, entry.extra);
      out.insert(out.end(), entry.data.begin(), entry.data.end());
    }
    centralDirOffset = static_cast<uint32_t>(out.size());
    for (const auto& entry : entries) {
      putLe32(out, 0x02014b50);
      putLe16(out, 20);  // version made by
      putLe16(out, 20);  // version needed
      putLe16(out, 0);   // flags
      putLe16(out, entry.method);
      putLe32(out, 0);  // time + date
      putLe32(out, 0);  // crc
      putLe32(out, static_cast<uint32_t>(entry.data.size()));
      putLe32(out, entry.uncompressedSize);
      putLe16(out, static_cast<uint16_t>(entry.name.size()));
      putLe16(out, static_cast<uint16_t>(entry.extra.size()));
      putLe16(out, static_cast<uint16_t>(entry.comment.size()));
      putLe16(out, 0);  // disk number start
      putLe16(out, 0);  // internal attributes
      putLe32(out, 0);  // external attributes
      putLe32(out, entry.localOffset);
      putBytes(out, entry.name);
      putBytes(out, entry.extra);
      putBytes(out, entry.comment);
    }
    if (hasDigitalSignature) {
      putLe32(out, 0x05054b50);
      putLe16(out, static_cast<uint16_t>(digitalSignature.size()));
      putBytes(out, digitalSignature);
    }
    const uint32_t centralDirSize = static_cast<uint32_t>(out.size()) - centralDirOffset;
    putLe32(out, 0x06054b50);
    putLe16(out, 0);  // this disk
    putLe16(out, 0);  // central directory disk
    putLe16(out, static_cast<uint16_t>(entries.size()));
    putLe16(out, static_cast<uint16_t>(entries.size()));
    putLe32(out, centralDirSize);
    putLe32(out, centralDirOffset);
    putLe16(out, 0);  // comment length
    return out;
  }

  uint32_t centralDirOffset = 0;

 private:
  struct Entry {
    std::string name;
    std::vector<uint8_t> data;
    uint32_t uncompressedSize;
    uint16_t method;
    std::string extra;
    std::string comment;
    uint32_t localOffset;
  };
  std::vector<Entry> entries;
  std::string digitalSignature;
  bool hasDigitalSignature = false;
};

class VectorSink : public Print {
 public:
  size_t write(uint8_t byte) override {
    bytes.push_back(byte);
    return 1;
  }
  size_t write(const uint8_t* data, size_t size) override {
    bytes.insert(bytes.end(), data, data + size);
    return size;
  }
  std::string text() const { return std::string(bytes.begin(), bytes.end()); }

 private:
  std::vector<uint8_t> bytes;
};

class BoundedSink : public Print {
 public:
  size_t write(uint8_t byte) override {
    bytes.push_back(byte);
    return 1;
  }
  size_t write(const uint8_t* data, size_t size) override {
    if (size > maxWrite) {
      oversizedWrite = true;
      return 0;
    }
    bytes.insert(bytes.end(), data, data + size);
    return size;
  }
  size_t maxWrite = 8;
  bool oversizedWrite = false;
  std::vector<uint8_t> bytes;
};

class PartialSink : public Print {
 public:
  size_t write(uint8_t byte) override { return write(&byte, 1); }
  size_t write(const uint8_t* data, size_t size) override {
    ++calls;
    const size_t count = std::min(size, maxWrite);
    bytes.insert(bytes.end(), data, data + count);
    return count;
  }
  size_t maxWrite = 3;
  size_t calls = 0;
  std::vector<uint8_t> bytes;
};

class ZipFileTest : public ::testing::Test {
 protected:
  // ZipFile keeps a reference to its path, so the fixture owns the string.
  const std::string path = "/books/sample.epub";

  void install(ZipBuilder& builder, const std::string& archiveComment = "") {
    std::vector<uint8_t> bytes = builder.build();
    centralDirOffset = builder.centralDirOffset;
    // the end-of-central-directory record is the last 22 bytes
    endOfDirectoryOffset = static_cast<uint32_t>(bytes.size()) - 22;
    bytes[bytes.size() - 2] = static_cast<uint8_t>(archiveComment.size());
    bytes[bytes.size() - 1] = static_cast<uint8_t>(archiveComment.size() >> 8);
    bytes.insert(bytes.end(), archiveComment.begin(), archiveComment.end());
    Storage.setFile(path, std::move(bytes));
  }

  static size_t sizeOf(ZipFile& zip, const char* name) {
    size_t size = 0;
    EXPECT_TRUE(zip.getInflatedFileSize(name, &size)) << name;
    return size;
  }

  static std::string extract(ZipFile& zip, const char* name) {
    size_t size = 0;
    uint8_t* data = zip.readFileToMemory(name, &size, true);
    if (!data) {
      ADD_FAILURE() << "cannot extract " << name;
      return "";
    }
    std::string text(reinterpret_cast<const char*>(data), size);
    EXPECT_EQ(data[size], '\0');
    free(data);
    return text;
  }

  bool touchedCentralDirectory() const {
    return std::any_of(HalFile::readOffsets.begin(), HalFile::readOffsets.end(),
                       [this](size_t offset) { return offset >= centralDirOffset; });
  }

  uint32_t centralDirOffset = 0;
  uint32_t endOfDirectoryOffset = 0;
};

TEST_F(ZipFileTest, ReportsSizesForStoredAndDeflatedEntries) {
  ZipBuilder builder;
  builder.addStored("mimetype", "application/epub+zip")
      .addDeflated("OEBPS/chapter.xhtml", DEFLATED_BYTES, static_cast<uint32_t>(DEFLATED_TEXT.size()));
  install(builder);

  ZipFile zip(path);
  EXPECT_EQ(sizeOf(zip, "mimetype"), 20u);
  EXPECT_EQ(sizeOf(zip, "OEBPS/chapter.xhtml"), DEFLATED_TEXT.size());
}

TEST_F(ZipFileTest, EnumeratesIdentitiesAcrossWindowAndRecordBoundaries) {
  const std::string maxName(255, 'n');
  const std::string tooLongName(256, 'n');
  ZipBuilder builder;
  builder.addStored("first.css", "a")
      .addStored(maxName, "bb", std::string(2048, 'x'), "comment")
      .addStored(tooLongName, "skip")
      .addDeflated("last.css", DEFLATED_BYTES, DEFLATED_TEXT.size());
  install(builder);

  ZipFile zip(path);
  std::vector<std::string> names;
  std::vector<uint32_t> crcs;
  std::vector<uint32_t> sizes;
  ASSERT_TRUE(zip.enumerateFileEntries([&](std::string_view name, uint32_t crc, uint32_t compressedSize) {
    names.emplace_back(name);
    crcs.push_back(crc);
    sizes.push_back(compressedSize);
  }));
  EXPECT_EQ(names, (std::vector<std::string>{"first.css", maxName, "last.css"}));
  EXPECT_EQ(crcs, (std::vector<uint32_t>{0, 0, 0}));
  EXPECT_EQ(sizes, (std::vector<uint32_t>{1, 2, static_cast<uint32_t>(DEFLATED_BYTES.size())}));
  EXPECT_FALSE(zip.isOpen());
}

TEST_F(ZipFileTest, RejectsAnIncompleteIdentityScanAfterAValidEntry) {
  ZipBuilder builder;
  auto bytes = builder.addStored("first.css", "a").addStored("second.css", "b").build();
  constexpr size_t secondNameLengthOffset = 46 + sizeof("first.css") - 1 + 28;
  bytes[builder.centralDirOffset + secondNameLengthOffset + 1] = 0xff;
  Storage.setFile(path, std::move(bytes));

  ZipFile zip(path);
  std::vector<std::string> names;
  EXPECT_FALSE(zip.enumerateFilePaths([&](std::string_view name) { names.emplace_back(name); }));
  EXPECT_EQ(names, (std::vector<std::string>{"first.css"}));
  EXPECT_FALSE(zip.isOpen());
}

TEST_F(ZipFileTest, ContentIdentityRejectsDuplicateOrUnreadableDirectoryEntries) {
  ZipBuilder builder;
  builder.addStored("chapter.xhtml", "image chapter").addStored("other.xhtml", "other");
  install(builder);
  ZipFile zip(path);
  uint32_t crc = 99, size = 99;
  ASSERT_TRUE(zip.getContentIdentity("chapter.xhtml", crc, size));
  EXPECT_EQ(crc, 0u);  // This test ZIP deliberately uses a zero CRC.
  EXPECT_EQ(size, 13u);
  EXPECT_FALSE(zip.getContentIdentity("missing.xhtml", crc, size));
  HalFile::shortReadOffset = centralDirOffset;
  EXPECT_FALSE(zip.getContentIdentity("chapter.xhtml", crc, size));

  ZipBuilder duplicate;
  duplicate.addStored("chapter.xhtml", "one").addStored("chapter.xhtml", "two");
  install(duplicate);
  ZipFile duplicateZip(path);
  EXPECT_FALSE(duplicateZip.getContentIdentity("chapter.xhtml", crc, size));
}

TEST_F(ZipFileTest, ContentIdentityBatchesLargeDirectoryScans) {
  ZipBuilder builder;
  for (int i = 0; i < 1024; ++i) builder.addStored("entry" + std::to_string(i), "content");
  install(builder);
  ZipFile zip(path);
  ASSERT_TRUE(zip.open());
  uint32_t crc = 0, size = 0;
  ASSERT_TRUE(zip.getContentIdentity("entry1023", crc, size));
  HalFile::readCalls = HalFile::seekCalls = HalFile::readBytes = 0;
  HalFile::readOffsets.clear();
  ASSERT_TRUE(zip.getContentIdentity("entry1023", crc, size));
  EXPECT_EQ(size, 7u);
  RecordProperty("identity_reads", static_cast<int>(HalFile::readCalls));
  RecordProperty("identity_seeks", static_cast<int>(HalFile::seekCalls));
  RecordProperty("identity_bytes", static_cast<int>(HalFile::readBytes));
  EXPECT_LT(HalFile::readCalls, 600u) << "reads=" << HalFile::readCalls << " bytes=" << HalFile::readBytes;
  EXPECT_LT(HalFile::seekCalls, 600u) << "seeks=" << HalFile::seekCalls;
}

TEST_F(ZipFileTest, ContentIdentitySkipsLargeUnmatchedFieldsWithBoundedReads) {
  for (const size_t extra : {62u, 78u, 172u, 173u, 1024u}) {
    ZipBuilder builder;
    for (int i = 0; i < 257; ++i) builder.addStored(std::to_string(10000 + i), "", std::string(extra, 'e'));
    install(builder);
    ZipFile zip(path);
    ASSERT_TRUE(zip.open());
    uint32_t crc = 0, size = 0;
    EXPECT_FALSE(zip.getContentIdentity("missing-entry", crc, size));
    HalFile::readCalls = HalFile::seekCalls = HalFile::readBytes = 0;
    EXPECT_FALSE(zip.getContentIdentity("missing-entry", crc, size));
    EXPECT_LE(HalFile::readCalls, 257u) << "extra=" << extra;
    EXPECT_LE(HalFile::seekCalls, 257u) << "extra=" << extra;
    EXPECT_LE(HalFile::readBytes, 257u * 46u + 112u) << "extra=" << extra;
    RecordProperty("identity_sparse_" + std::to_string(extra) + "_bytes", static_cast<int>(HalFile::readBytes));
  }
}

TEST_F(ZipFileTest, ContentIdentityResumesBatchingAfterLargeRecords) {
  ZipBuilder builder;
  for (int i = 0; i < 12; ++i) builder.addStored("long" + std::to_string(i), "", std::string(1024, 'e'));
  for (int i = 0; i < 512; ++i) builder.addStored("short" + std::to_string(i), "");
  install(builder);
  ZipFile zip(path);
  ASSERT_TRUE(zip.open());
  uint32_t crc = 0, size = 0;
  EXPECT_FALSE(zip.getContentIdentity("missing-entry", crc, size));
  HalFile::readCalls = HalFile::seekCalls = 0;
  EXPECT_FALSE(zip.getContentIdentity("missing-entry", crc, size));
  EXPECT_LT(HalFile::readCalls, 320u);
  EXPECT_LT(HalFile::seekCalls, 30u);
}

TEST_F(ZipFileTest, ContentIdentityHandlesWindowBoundariesAndLongSkippedFields) {
  ZipBuilder builder;
  const std::string longName = std::string(330, 'x') + ".xhtml";
  builder.addStored("other", "a", std::string(401, 'e'), std::string(257, 'c'))
      .addStored(longName, "long chapter")
      .addStored("last", "z");
  install(builder);
  ZipFile zip(path);
  uint32_t crc = 99, size = 99;
  int yields = 0;
  ASSERT_TRUE(zip.getContentIdentity(
      longName.c_str(), crc, size, [](void* context) { ++*static_cast<int*>(context); }, &yields));
  EXPECT_EQ(size, 12u);
  EXPECT_EQ(yields, 3);
  EXPECT_FALSE(zip.getContentIdentity((longName + "missing").c_str(), crc, size));

  ZipBuilder duplicate;
  const std::string uniqueName = "y" + longName.substr(1);
  duplicate.addStored(longName, "one")
      .addStored(uniqueName, "unique", std::string(200, 'e'))
      .addStored(longName, "two");
  install(duplicate);
  ZipFile duplicateZip(path);
  ASSERT_TRUE(duplicateZip.getContentIdentity(uniqueName.c_str(), crc, size));
  EXPECT_EQ(size, 6u);
  EXPECT_FALSE(duplicateZip.getContentIdentity(longName.c_str(), crc, size));
}

TEST_F(ZipFileTest, ContentIdentityRetainsCrcAcrossHeaderAndNameBoundaries) {
  ZipBuilder builder;
  const std::string name(330, 'x');
  builder.addStored(std::string(29, 'a'), "first").addStored(name, "long chapter");
  auto bytes = builder.build();
  const size_t header = builder.centralDirOffset + 46 + 29;
  bytes[header + 16] = 0x78;
  bytes[header + 17] = 0x56;
  bytes[header + 18] = 0x34;
  bytes[header + 19] = 0x12;
  Storage.setFile(path, std::move(bytes));
  ZipFile zip(path);
  uint32_t crc = 0, size = 0;
  ASSERT_TRUE(zip.getContentIdentity(name.c_str(), crc, size));
  EXPECT_EQ(crc, 0x12345678u);
  EXPECT_EQ(size, 12u);
}

TEST_F(ZipFileTest, ContentIdentityRejectsMalformedLaterHeaderAndFailedSkipSeek) {
  ZipBuilder malformed;
  malformed.addStored("match", "a").addStored("later", "b");
  auto bytes = malformed.build();
  bytes[malformed.centralDirOffset + 46 + 5] = 0;
  Storage.setFile(path, std::move(bytes));
  ZipFile badZip(path);
  uint32_t crc = 0, size = 0;
  EXPECT_FALSE(badZip.getContentIdentity("match", crc, size));

  ZipBuilder skipped;
  skipped.addStored("skipper", "", std::string(1024, 'x')).addStored("needle", "text");
  install(skipped);
  ZipFile zip(path);
  ASSERT_TRUE(zip.open());
  ASSERT_TRUE(zip.getContentIdentity("needle", crc, size));
  HalFile::readCalls = HalFile::seekCalls = 0;
  ASSERT_TRUE(zip.getContentIdentity("needle", crc, size));
  ASSERT_GE(HalFile::seekCalls, 2u);
  HalFile::readCalls = HalFile::seekCalls = 0;
  HalFile::failSeekCall = 2;
  EXPECT_FALSE(zip.getContentIdentity("needle", crc, size));
  HalFile::failSeekCall = 0;
}

TEST_F(ZipFileTest, ContentIdentityRejectsFailedOrShortWindowReads) {
  ZipBuilder builder;
  for (int i = 0; i < 40; ++i) builder.addStored("chapter" + std::to_string(i), "text");
  install(builder);
  ZipFile zip(path);
  ASSERT_TRUE(zip.open());
  uint32_t crc = 0, size = 0;
  ASSERT_TRUE(zip.getContentIdentity("chapter39", crc, size));
  HalFile::readCalls = HalFile::seekCalls = 0;
  ASSERT_TRUE(zip.getContentIdentity("chapter39", crc, size));
  const size_t reads = HalFile::readCalls;
  ASSERT_GT(reads, 1u);
  for (size_t failed = 1; failed <= reads; ++failed) {
    HalFile::readCalls = HalFile::seekCalls = 0;
    HalFile::failReadCall = failed;
    EXPECT_FALSE(zip.getContentIdentity("chapter39", crc, size)) << "failed read " << failed;
    HalFile::failReadCall = 0;
    HalFile::readCalls = HalFile::seekCalls = 0;
    HalFile::shortReadCall = failed;
    EXPECT_FALSE(zip.getContentIdentity("chapter39", crc, size)) << "short read " << failed;
    HalFile::shortReadCall = 0;
  }
}

TEST_F(ZipFileTest, ContentIdentityFindsEntriesAcrossVariedDirectoryLayouts) {
  uint32_t random = 0x2468ace1u;
  const auto next = [&random]() {
    random = random * 1664525u + 1013904223u;
    return random;
  };
  for (int fixture = 0; fixture < 64; ++fixture) {
    ZipBuilder builder;
    std::vector<std::string> names;
    std::vector<size_t> sizes;
    for (int entry = 0; entry < 8; ++entry) {
      std::string name(next() % 330, static_cast<char>('a' + entry));
      name += '-' + std::to_string(entry);
      const std::string content(next() % 100, 'p');
      builder.addStored(name, content, std::string(next() % 300, 'e'), std::string(next() % 300, 'c'));
      names.push_back(std::move(name));
      sizes.push_back(content.size());
    }
    install(builder);
    ZipFile zip(path);
    for (size_t i = 0; i < names.size(); ++i) {
      uint32_t crc = 99, size = 99;
      ASSERT_TRUE(zip.getContentIdentity(names[i].c_str(), crc, size)) << "fixture=" << fixture << " entry=" << i;
      EXPECT_EQ(crc, 0u);
      EXPECT_EQ(size, sizes[i]);
    }
    uint32_t crc = 0, size = 0;
    EXPECT_FALSE(zip.getContentIdentity("not present", crc, size));
  }
}

TEST_F(ZipFileTest, ReportsCloseFailureAndRemainsReusable) {
  ZipBuilder builder;
  builder.addStored("content", "text");
  install(builder);
  ZipFile zip(path);
  ASSERT_TRUE(zip.open());
  HalFile::failNextClose = true;
  EXPECT_FALSE(zip.close());
  EXPECT_FALSE(zip.isOpen());
  EXPECT_TRUE(zip.close());
  ASSERT_TRUE(zip.open());
  EXPECT_TRUE(zip.close());
}

TEST_F(ZipFileTest, IndexedSizesPreserveDuplicateCursorAndHashCollisions) {
  ZipBuilder builder;
  builder.addStored("duplicate", "a");
  for (int i = 0; i < 100; ++i) builder.addStored("chapter" + std::to_string(i), std::string(i + 1, 'x'));
  // These distinct paths have the same FNV-1a 32-bit hash.
  builder.addStored("kfyxybxdzahk.xhtml", "one")
      .addStored("duplicate", "longer")
      .addStored("ziymgsxjxqli.xhtml", "12345")
      .addStored("Texte/école-章.xhtml", "unicode");
  install(builder);
  ZipFile baseline(path), candidate(path);
  ZipFile::SizeIndex index;
  const std::string scratch = "/scratch";
  candidate.enableSizeIndex(index, scratch);
  ASSERT_TRUE(baseline.open());
  ASSERT_TRUE(candidate.open());
  const std::vector<std::string> names = {"chapter99",          "duplicate",          "duplicate",
                                          "kfyxybxdzahk.xhtml", "ziymgsxjxqli.xhtml", "duplicate",
                                          "chapter0",           "duplicate",          "Texte/école-章.xhtml"};
  for (const auto& name : names) {
    size_t expected = 0, actual = 0;
    ASSERT_TRUE(baseline.getInflatedFileSize(name.c_str(), &expected)) << name;
    ASSERT_TRUE(candidate.getInflatedFileSize(name.c_str(), &actual)) << name;
    EXPECT_EQ(actual, expected) << name;
  }
  uint32_t random = 0x392abb31u;
  for (int i = 0; i < 500; ++i) {
    random = random * 1664525u + 1013904223u;
    const std::string name = i % 7 == 0 ? "duplicate" : "chapter" + std::to_string(random % 100);
    size_t expected = 0, actual = 0;
    ASSERT_TRUE(baseline.getInflatedFileSize(name.c_str(), &expected));
    ASSERT_TRUE(candidate.getInflatedFileSize(name.c_str(), &actual));
    EXPECT_EQ(actual, expected) << name;
  }
}

TEST_F(ZipFileTest, IndexedSizesRejectFailedLookupReadAndCanRetry) {
  ZipBuilder builder;
  for (int i = 0; i < 100; ++i) builder.addStored("chapter" + std::to_string(i), "x");
  install(builder);
  ZipFile candidate(path);
  ZipFile::SizeIndex index;
  const std::string scratch = "/scratch";
  candidate.enableSizeIndex(index, scratch);
  ASSERT_TRUE(candidate.open());
  size_t size = 0;
  ASSERT_TRUE(candidate.getInflatedFileSize("chapter99", &size));
  HalFile::failReadCall = HalFile::readCalls + 1;
  EXPECT_FALSE(candidate.getInflatedFileSize("chapter0", &size));
  HalFile::failReadCall = 0;
  EXPECT_TRUE(candidate.getInflatedFileSize("chapter0", &size));
}

TEST_F(ZipFileTest, IndexSpillsWhenMemoryIsConstrainedAndCleansUp) {
  ZipBuilder builder;
  for (int i = 0; i < 600; ++i) builder.addStored("chapter" + std::to_string(i), std::string(i % 17, 'x'));
  builder.addStored("duplicate", "a")
      .addStored("kfyxybxdzahk.xhtml", "one")
      .addStored("duplicate", "longer")
      .addStored("ziymgsxjxqli.xhtml", "12345")
      .addStored("Texte/école-章.xhtml", "unicode");
  install(builder);
  ZipFile baseline(path), candidate(path);
  ZipFile::SizeIndex index;
  const std::string scratch = "/scratch";
  candidate.enableSizeIndex(index, scratch);
  ASSERT_TRUE(candidate.open());
  ASSERT_TRUE(baseline.open());
  zipTestHeapFree = 16 * 1024;
  size_t size = 0;
  const bool found = candidate.getInflatedFileSize("chapter599", &size);
  zipTestHeapFree = 380 * 1024;
  ASSERT_TRUE(found);
  EXPECT_EQ(size, 599u % 17);
  EXPECT_TRUE(candidate.getInflatedFileSize("chapter0", &size));
  EXPECT_EQ(size, 0u);
  for (const auto* name :
       {"duplicate", "kfyxybxdzahk.xhtml", "duplicate", "ziymgsxjxqli.xhtml", "duplicate", "Texte/école-章.xhtml"}) {
    size_t expected = 0;
    ASSERT_TRUE(baseline.getInflatedFileSize(name, &expected));
    ASSERT_TRUE(candidate.getInflatedFileSize(name, &size));
    EXPECT_EQ(size, expected) << name;
  }
  EXPECT_TRUE(candidate.close());
  EXPECT_FALSE(Storage.exists("/scratch/zip-index-0.a.tmp"));
  EXPECT_FALSE(Storage.exists("/scratch/zip-index-0.b.tmp"));
}

TEST_F(ZipFileTest, OversizedDirectoryUsesBoundedSpillIndex) {
  ZipBuilder builder;
  for (int i = 0; i < 9800; ++i) builder.addStored("chapter" + std::to_string(i), std::string(i % 7, 'x'));
  install(builder);
  ZipFile candidate(path);
  ZipFile::SizeIndex index;
  const std::string scratch = "/scratch";
  candidate.enableSizeIndex(index, scratch);
  ASSERT_TRUE(candidate.open());
  size_t size = 0;
  ASSERT_TRUE(candidate.getInflatedFileSize("chapter9799", &size));
  EXPECT_EQ(size, 9799u % 7);
  ASSERT_TRUE(candidate.getInflatedFileSize("chapter100", &size));
  EXPECT_EQ(size, 100u % 7);
  EXPECT_TRUE(candidate.close());
  EXPECT_FALSE(Storage.exists("/scratch/zip-index-0.a.tmp"));
  EXPECT_FALSE(Storage.exists("/scratch/zip-index-0.b.tmp"));
}

TEST_F(ZipFileTest, SpillWriteFailureDoesNotDestroyExistingScratch) {
  ZipBuilder builder;
  for (int i = 0; i < 100; ++i) builder.addStored("chapter" + std::to_string(i), "x");
  install(builder);
  HalFile existing = Storage.open("/scratch/zip-index-0.a.tmp", O_RDWR | O_CREAT | O_EXCL);
  ASSERT_TRUE(existing);
  const uint8_t marker[] = {1, 2, 3};
  ASSERT_EQ(existing.write(marker, sizeof(marker)), sizeof(marker));
  ASSERT_TRUE(existing.close());
  const uint8_t staleMarker[] = {'X', 'P', 'Z', 'I', 'D', 'X', 1, 0};
  for (const char* name : {"/scratch/zip-index-1.a.tmp", "/scratch/zip-index-1.b.tmp"}) {
    HalFile stale = Storage.open(name, O_RDWR | O_CREAT | O_EXCL);
    ASSERT_TRUE(stale);
    ASSERT_EQ(stale.write(staleMarker, sizeof(staleMarker)), sizeof(staleMarker));
    ASSERT_TRUE(stale.close());
  }
  ZipFile candidate(path);
  ZipFile::SizeIndex index;
  const std::string scratch = "/scratch";
  candidate.enableSizeIndex(index, scratch);
  ASSERT_TRUE(candidate.open());
  zipTestHeapFree = 16 * 1024;
  HalFile::failNextWrite = true;
  size_t size = 0;
  const bool found = candidate.getInflatedFileSize("chapter99", &size);
  zipTestHeapFree = 380 * 1024;
  EXPECT_TRUE(found);
  EXPECT_EQ(size, 1u);
  EXPECT_TRUE(candidate.close());
  EXPECT_TRUE(Storage.exists("/scratch/zip-index-0.a.tmp"));
  EXPECT_FALSE(Storage.exists("/scratch/zip-index-1.a.tmp"));
  EXPECT_FALSE(Storage.exists("/scratch/zip-index-1.b.tmp"));
  HalFile check = Storage.open("/scratch/zip-index-0.a.tmp", O_RDONLY);
  uint8_t actual[sizeof(marker)]{};
  ASSERT_EQ(check.read(actual, sizeof(actual)), sizeof(actual));
  EXPECT_EQ(memcmp(marker, actual, sizeof(marker)), 0);
  EXPECT_TRUE(check.close());
  EXPECT_TRUE(Storage.remove("/scratch/zip-index-0.a.tmp"));
}

TEST_F(ZipFileTest, IndexUnavailableStillAllowsCheckedSequentialLookup) {
  ZipBuilder builder;
  for (int i = 0; i < 100; ++i) builder.addStored("chapter" + std::to_string(i), "x");
  install(builder);
  ZipFile candidate(path);
  ZipFile::SizeIndex index;
  const std::string scratch = "/scratch";
  candidate.enableSizeIndex(index, scratch);
  ASSERT_TRUE(candidate.open());
  zipTestHeapFree = 8 * 1024;
  size_t size = 0;
  const bool found = candidate.getInflatedFileSize("chapter99", &size);
  zipTestHeapFree = 380 * 1024;
  EXPECT_TRUE(found);
  EXPECT_EQ(size, 1u);
}

TEST_F(ZipFileTest, FailedReadySpillReadFallsBackWithoutLosingCursor) {
  ZipBuilder builder;
  builder.addStored("duplicate", "first");
  for (int i = 0; i < 600; ++i) builder.addStored("chapter" + std::to_string(i), "x");
  builder.addStored("duplicate", "second");
  install(builder);
  ZipFile candidate(path);
  ZipFile::SizeIndex index;
  const std::string scratch = "/scratch";
  candidate.enableSizeIndex(index, scratch);
  ASSERT_TRUE(candidate.open());
  zipTestHeapFree = 16 * 1024;
  size_t size = 0;
  const bool built = candidate.getInflatedFileSize("chapter599", &size);
  zipTestHeapFree = 380 * 1024;
  ASSERT_TRUE(built);
  HalFile::failReadCall = HalFile::readCalls + 1;
  ASSERT_TRUE(candidate.getInflatedFileSize("duplicate", &size));
  HalFile::failReadCall = 0;
  EXPECT_EQ(size, 6u);
  EXPECT_FALSE(Storage.exists("/scratch/zip-index-0.a.tmp"));
  EXPECT_FALSE(Storage.exists("/scratch/zip-index-0.b.tmp"));
}

TEST_F(ZipFileTest, SequentialReadFailureDoesNotWrapToWrongDuplicate) {
  ZipBuilder builder;
  builder.addStored("duplicate", "first").addStored("marker", "x").addStored("duplicate", "second");
  install(builder);
  ZipFile candidate(path);
  ASSERT_TRUE(candidate.open());
  size_t size = 0;
  ASSERT_TRUE(candidate.getInflatedFileSize("marker", &size));
  const size_t secondDuplicate = centralDirOffset + 46 + 9 + 46 + 6;
  HalFile::failReadOffset = secondDuplicate;
  EXPECT_FALSE(candidate.getInflatedFileSize("duplicate", &size));
  HalFile::failReadOffset = SIZE_MAX;
  ASSERT_TRUE(candidate.getInflatedFileSize("duplicate", &size));
  EXPECT_EQ(size, 6u);
}

TEST_F(ZipFileTest, SignedCentralDirectoryWrapsWithoutMaskingReadErrors) {
  for (const size_t signatureLength : {size_t{3}, size_t{80}}) {
    ZipBuilder builder;
    builder.addStored("first", "1").addStored("last", "22").withDigitalSignature(std::string(signatureLength, 's'));
    install(builder);
    ZipFile candidate(path);
    ASSERT_TRUE(candidate.open());
    size_t size = 0;
    ASSERT_TRUE(candidate.getInflatedFileSize("last", &size));
    HalFile::failReadOffset = endOfDirectoryOffset - 6 - signatureLength;
    EXPECT_FALSE(candidate.getInflatedFileSize("first", &size));
    HalFile::failReadOffset = SIZE_MAX;
    ASSERT_TRUE(candidate.getInflatedFileSize("first", &size));
    EXPECT_EQ(size, 1u);
    EXPECT_FALSE(candidate.getInflatedFileSize("missing", &size));
  }
}

TEST_F(ZipFileTest, SourceSeekFailureWhileBuildingIndexDoesNotFallBack) {
  ZipBuilder builder;
  for (int i = 0; i < 100; ++i) builder.addStored("chapter" + std::to_string(i), "x");
  install(builder);
  ZipFile candidate(path);
  ZipFile::SizeIndex index;
  const std::string scratch = "/scratch";
  candidate.enableSizeIndex(index, scratch);
  ASSERT_TRUE(candidate.open());
  size_t size = 0;
  ASSERT_TRUE(candidate.getInflatedFileSize("chapter0", &size));
  // Initial seek plus 32 skipped records precede the index's directory seek.
  HalFile::failSeekCall = HalFile::seekCalls + 34;
  EXPECT_FALSE(candidate.getInflatedFileSize("chapter99", &size));
  HalFile::failSeekCall = 0;
  EXPECT_TRUE(candidate.getInflatedFileSize("chapter99", &size));
}

TEST_F(ZipFileTest, SpillMergeFailuresRemoveOnlyOwnedFiles) {
  const auto compare = [](void*, const SpillIndex::Record& a, const SpillIndex::Record& b, int& order) {
    order = a.offset < b.offset ? -1 : (a.offset > b.offset ? 1 : 0);
    return true;
  };
  for (int failure = 0; failure < 3; ++failure) {
    {
      SpillIndex index("/scratch/merge-a", "/scratch/merge-b", compare, nullptr);
      for (uint32_t i = 0; i < 6200; ++i) ASSERT_TRUE(index.append({6200 - i, i}));
      if (failure == 0) HalFile::failReadCall = HalFile::readCalls + 1;
      if (failure == 1) HalFile::failSeekCall = HalFile::seekCalls + 1;
      if (failure == 2) HalFile::failNextClose = true;
      EXPECT_FALSE(index.finish());
      HalFile::failReadCall = HalFile::failSeekCall = 0;
    }
    EXPECT_FALSE(Storage.exists("/scratch/merge-a"));
    EXPECT_FALSE(Storage.exists("/scratch/merge-b"));
  }
}

TEST_F(ZipFileTest, SpillLookupCacheMatchesEveryRecordWithFewerReads) {
  const auto compare = [](void*, const SpillIndex::Record& a, const SpillIndex::Record& b, int& order) {
    order = a.offset < b.offset ? -1 : (a.offset > b.offset ? 1 : 0);
    return true;
  };
  for (const uint32_t count : {1U, 127U, 128U, 129U, 511U, 512U, 513U, 7169U, 16384U, 65535U}) {
    SpillIndex index("/scratch/cache-a", "/scratch/cache-b", compare, nullptr);
    for (uint32_t i = 0; i < count; ++i) ASSERT_TRUE(index.append({count - i, i}));
    const size_t readsBefore = HalFile::readCalls;
    const size_t bytesBefore = HalFile::readBytes;
    const size_t seeksBefore = HalFile::seekCalls;
    ASSERT_TRUE(index.finish()) << count;
    if (count == 7169) {
      RecordProperty("finish_reads", static_cast<int>(HalFile::readCalls - readsBefore));
      RecordProperty("finish_seeks", static_cast<int>(HalFile::seekCalls - seeksBefore));
      RecordProperty("finish_read_bytes", static_cast<int>(HalFile::readBytes - bytesBefore));
      EXPECT_LT(HalFile::readCalls - readsBefore, 600U);
      EXPECT_LT(HalFile::seekCalls - seeksBefore, 600U);
    }
    const size_t capacity = std::min<size_t>(3840, ((std::min<size_t>(count, 4095) + 127) / 128) * 128);
    for (uint32_t i = 0; i < count; ++i) {
      size_t lo = 0, hi = count, node = 0;
      while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (mid == i) break;
        if (i < mid) {
          hi = mid;
          node = node * 2 + 1;
        } else {
          lo = mid + 1;
          node = node * 2 + 2;
        }
      }
      SpillIndex::Record record{};
      bool unique = false;
      const size_t beforeRead = HalFile::readCalls;
      ASSERT_TRUE(index.read(i, record, node, &unique)) << count << ":" << i;
      if (node < capacity) EXPECT_EQ(HalFile::readCalls, beforeRead) << count << ":" << i;
      EXPECT_EQ(record.hash, i + 1) << count << ":" << i;
      EXPECT_EQ(record.offset, count - i - 1) << count << ":" << i;
      EXPECT_EQ(unique, count > 21U * 256U) << count << ":" << i;
    }
  }
}

TEST_F(ZipFileTest, SpillLookupCacheRejectsReadSeekAndShortReadFailures) {
  const auto compare = [](void*, const SpillIndex::Record& a, const SpillIndex::Record& b, int& order) {
    order = a.offset < b.offset ? -1 : (a.offset > b.offset ? 1 : 0);
    return true;
  };
  for (int failure = 0; failure < 4; ++failure) {
    {
      SpillIndex index("/scratch/cache-a", "/scratch/cache-b", compare, nullptr);
      for (uint32_t i = 0; i < 512; ++i) ASSERT_TRUE(index.append({i + 1, i}));
      if (failure == 0) HalFile::failReadCall = HalFile::readCalls + 1;
      if (failure == 1) HalFile::failSeekCall = HalFile::seekCalls + 1;
      if (failure == 2) HalFile::shortReadCall = HalFile::readCalls + 1;
      if (failure == 3) HalFile::failReadOffset = 8 + 256 * sizeof(SpillIndex::Record);
      EXPECT_FALSE(index.finish()) << failure;
      HalFile::failReadCall = HalFile::failSeekCall = HalFile::shortReadCall = 0;
      HalFile::failReadOffset = SIZE_MAX;
    }
    EXPECT_FALSE(Storage.exists("/scratch/cache-a"));
    EXPECT_FALSE(Storage.exists("/scratch/cache-b"));
  }
}

TEST_F(ZipFileTest, SpillLookupCacheHandlesPartialAllocationAndHashCollisions) {
  const auto compare = [](void*, const SpillIndex::Record& a, const SpillIndex::Record& b, int& order) {
    order = a.offset < b.offset ? -1 : (a.offset > b.offset ? 1 : 0);
    return true;
  };
  constexpr uint32_t count = 6200;
  for (int slabs : {0, 1, 2, 8}) {
    SpillIndex index("/scratch/cache-a", "/scratch/cache-b", compare, nullptr);
    for (uint32_t j = count; j > 0; --j) {
      const uint32_t i = j - 1;
      ASSERT_TRUE(index.append({i / 2 + 1, i}));
    }
    zipTestHeapChecks = slabs;
    ASSERT_TRUE(index.finish()) << slabs;
    zipTestHeapChecks = -1;
    for (uint32_t i = 0; i < count; ++i) {
      SpillIndex::Record record{};
      bool unique = true;
      ASSERT_TRUE(index.read(i, record, SIZE_MAX, &unique)) << slabs << ":" << i;
      EXPECT_EQ(record.hash, i / 2 + 1);
      EXPECT_EQ(record.offset, i);
      EXPECT_FALSE(unique);
    }
  }
}

TEST_F(ZipFileTest, SpillLookupCachePreservesMixedUniqueAndDuplicateHashes) {
  const auto compare = [](void*, const SpillIndex::Record& a, const SpillIndex::Record& b, int& order) {
    order = a.offset < b.offset ? -1 : (a.offset > b.offset ? 1 : 0);
    return true;
  };
  constexpr uint32_t count = 6200;
  SpillIndex index("/scratch/cache-a", "/scratch/cache-b", compare, nullptr);
  for (uint32_t j = count; j > 0; --j) {
    const uint32_t i = j - 1;
    const uint32_t hash = i < 3000 ? i / 2 + 1 : 1501 + i - 3000;
    ASSERT_TRUE(index.append({hash, i}));
  }
  ASSERT_TRUE(index.finish());
  for (uint32_t i = 0; i < count; ++i) {
    SpillIndex::Record record{};
    bool unique = false;
    ASSERT_TRUE(index.read(i, record, SIZE_MAX, &unique));
    EXPECT_EQ(record.hash, i < 3000 ? i / 2 + 1 : 1501 + i - 3000);
    EXPECT_EQ(record.offset, i);
    EXPECT_EQ(unique, i >= 3000);
  }
}

TEST_F(ZipFileTest, ExtractsStoredAndDeflatedEntriesToMemory) {
  ZipBuilder builder;
  builder.addStored("mimetype", "application/epub+zip")
      .addDeflated("OEBPS/chapter.xhtml", DEFLATED_BYTES, static_cast<uint32_t>(DEFLATED_TEXT.size()));
  install(builder);

  ZipFile zip(path);
  EXPECT_EQ(extract(zip, "OEBPS/chapter.xhtml"), DEFLATED_TEXT);
  EXPECT_EQ(extract(zip, "mimetype"), "application/epub+zip");
}

TEST_F(ZipFileTest, StreamsEntriesInChunks) {
  ZipBuilder builder;
  builder.addStored("mimetype", "application/epub+zip")
      .addDeflated("OEBPS/chapter.xhtml", DEFLATED_BYTES, static_cast<uint32_t>(DEFLATED_TEXT.size()));
  install(builder);

  ZipFile zip(path);
  VectorSink deflated;
  ASSERT_TRUE(zip.readFileToStream("OEBPS/chapter.xhtml", deflated, 16));
  EXPECT_EQ(deflated.text(), DEFLATED_TEXT);
  VectorSink stored;
  ASSERT_TRUE(zip.readFileToStream("mimetype", stored, 7));
  EXPECT_EQ(stored.text(), "application/epub+zip");
}

TEST_F(ZipFileTest, StoredReadFailureNeverCallsSinkOrReportsEarlyStopSuccess) {
  for (const bool earlyStop : {false, true}) {
    ZipBuilder builder;
    builder.addStored("content", "payload");
    install(builder);
    ZipFile zip(path);
    ASSERT_TRUE(zip.open());
    ASSERT_EQ(sizeOf(zip, "content"), 7u);
    // Local header succeeds; the next read of stored payload returns -1.
    HalFile::failReadCall = HalFile::readCalls + 2;
    BoundedSink sink;
    EXPECT_FALSE(zip.readFileToStream("content", sink, 8, earlyStop));
    EXPECT_FALSE(sink.oversizedWrite);
    EXPECT_TRUE(sink.bytes.empty());
  }
}

TEST_F(ZipFileTest, FailedPayloadSeekDoesNotReturnFilenameBytes) {
  for (const bool compressed : {false, true}) {
    for (const bool stream : {false, true}) {
      ZipBuilder builder;
      if (compressed)
        builder.addDeflated("content", DEFLATED_BYTES, static_cast<uint32_t>(DEFLATED_TEXT.size()));
      else
        builder.addStored("content", "payload");
      install(builder);
      ZipFile zip(path);
      ASSERT_TRUE(zip.open());
      ASSERT_EQ(sizeOf(zip, "content"), compressed ? DEFLATED_TEXT.size() : 7u);
      const size_t readsBeforeExtraction = HalFile::readCalls;
      // The first seek reads the local header; fail the seek to its payload.
      HalFile::failSeekCall = HalFile::seekCalls + 2;
      if (stream) {
        BoundedSink sink;
        EXPECT_FALSE(zip.readFileToStream("content", sink, 8));
        EXPECT_TRUE(sink.bytes.empty());
      } else {
        uint8_t* data = zip.readFileToMemory("content");
        EXPECT_EQ(data, nullptr);
        free(data);
      }
      EXPECT_EQ(HalFile::readCalls, readsBeforeExtraction + 1);
    }
  }
}

TEST_F(ZipFileTest, RejectsHugeStoredEntryBeforeAllocatingOrReadingPayload) {
  ZipBuilder builder;
  builder.addStored("content", "payload");
  auto bytes = builder.build();
  // The central-directory record claims a 4 GiB uncompressed stored item.
  std::fill_n(bytes.begin() + builder.centralDirOffset + 24, 4, 0xff);
  Storage.setFile(path, std::move(bytes));
  ZipFile zip(path);
  ASSERT_TRUE(zip.open());
  size_t inflatedSize = 0;
  ASSERT_TRUE(zip.getInflatedFileSize("content", &inflatedSize));
  ASSERT_EQ(inflatedSize, 0xffffffffu);
  const size_t readsBeforeExtraction = HalFile::readCalls;
  // If an implementation reaches the huge read, fail it before touching the buffer.
  HalFile::failReadCall = readsBeforeExtraction + 2;
  uint8_t* data = zip.readFileToMemory("content", nullptr, true);
  EXPECT_EQ(data, nullptr);
  EXPECT_EQ(HalFile::readCalls, readsBeforeExtraction + 1);
  free(data);
}

TEST_F(ZipFileTest, RejectsImpossibleStoredStreamBeforeCallingEarlyStopSink) {
  ZipBuilder builder;
  builder.addStored("content", "payload");
  auto bytes = builder.build();
  // Claim more stored bytes than remain in the entire archive.
  std::fill_n(bytes.begin() + builder.centralDirOffset + 24, 4, 0xff);
  Storage.setFile(path, std::move(bytes));
  ZipFile zip(path);
  PartialSink sink;
  EXPECT_FALSE(zip.readFileToStream("content", sink, 8, true));
  EXPECT_EQ(sink.calls, 0u);
  EXPECT_TRUE(sink.bytes.empty());
}

TEST_F(ZipFileTest, LookupCacheDoesNotOutliveTheOpenArchive) {
  ZipBuilder before;
  before.addStored("a.txt", "aaaa").addStored("b.txt", "bb");
  install(before);

  ZipFile zip(path);
  EXPECT_EQ(sizeOf(zip, "b.txt"), 2u);

  // replace the archive while the ZipFile lives on; same total length keeps
  // the central directory where the remembered zip details expect it
  ZipBuilder after;
  after.addStored("a.txt", "aa").addStored("b.txt", "bbbb");
  install(after);
  EXPECT_EQ(sizeOf(zip, "b.txt"), 4u);
}

TEST_F(ZipFileTest, ExtractAfterSizeQuerySkipsTheCentralDirectory) {
  ZipBuilder builder;
  builder.addStored("a.txt", "aaaa").addStored("b.txt", "bb").addStored("c.txt", "c");
  install(builder);

  ZipFile zip(path);
  // the lookup is only remembered while the archive stays open
  ASSERT_TRUE(zip.open());
  EXPECT_EQ(sizeOf(zip, "b.txt"), 2u);
  HalFile::readOffsets.clear();
  EXPECT_EQ(extract(zip, "b.txt"), "bb");
  EXPECT_FALSE(touchedCentralDirectory());

  // A different entry is a cache miss and must scan again.
  HalFile::readOffsets.clear();
  EXPECT_EQ(extract(zip, "c.txt"), "c");
  EXPECT_TRUE(touchedCentralDirectory());
}

TEST_F(ZipFileTest, AlternatingLookupsWrapAroundTheDirectoryCursor) {
  ZipBuilder builder;
  builder.addStored("one", "1").addStored("two", "22").addStored("three", "333").addStored("four", "4444");
  install(builder);

  ZipFile zip(path);
  // The cursor only survives while the archive stays open, as it does while
  // an EPUB loads. Each lookup then starts from the previous match, so going
  // backwards forces the scan to run off the end and wrap.
  ASSERT_TRUE(zip.open());
  EXPECT_EQ(sizeOf(zip, "four"), 4u);
  HalFile::readOffsets.clear();
  EXPECT_EQ(sizeOf(zip, "one"), 1u);
  // The known directory boundary lets the scan wrap without reading the footer.
  ASSERT_FALSE(HalFile::readOffsets.empty());
  EXPECT_EQ(HalFile::readOffsets.front(), centralDirOffset);
  EXPECT_EQ(sizeOf(zip, "three"), 3u);
  EXPECT_EQ(sizeOf(zip, "two"), 2u);
  EXPECT_EQ(sizeOf(zip, "four"), 4u);
  EXPECT_EQ(sizeOf(zip, "three"), 3u);
  EXPECT_EQ(sizeOf(zip, "one"), 1u);
}

TEST_F(ZipFileTest, MissingNamesFailWithoutBreakingLaterLookups) {
  ZipBuilder builder;
  builder.addStored("one.txt", "1").addStored("two.txt", "22").addStored("three.txt", "333");
  install(builder);

  ZipFile zip(path);
  ASSERT_TRUE(zip.open());
  size_t size = 0;
  EXPECT_FALSE(zip.getInflatedFileSize("missing.txt", &size));
  // Same length, different bytes; and a prefix of a real name.
  EXPECT_FALSE(zip.getInflatedFileSize("ona.txt", &size));
  EXPECT_FALSE(zip.getInflatedFileSize("one.tx", &size));
  EXPECT_EQ(sizeOf(zip, "two.txt"), 2u);
  // From a cursor in the middle of the directory the miss must wrap once and stop.
  EXPECT_FALSE(zip.getInflatedFileSize("missing.txt", &size));
  EXPECT_EQ(sizeOf(zip, "one.txt"), 1u);
  EXPECT_EQ(nullptr, zip.readFileToMemory("missing.txt"));
}

TEST_F(ZipFileTest, SkipsOversizedNamesAndEntriesWithExtraFieldsAndComments) {
  const std::string longName(300, 'n');
  ZipBuilder builder;
  builder.addStored(longName, "long")
      .addStored("with-extra", "extra", std::string(12, 'x'), "a comment")
      .addStored("plain", "plain!");
  install(builder);

  ZipFile zip(path);
  ASSERT_TRUE(zip.open());
  size_t size = 0;
  EXPECT_FALSE(zip.getInflatedFileSize(longName.c_str(), &size));
  EXPECT_EQ(sizeOf(zip, "plain"), 6u);
  EXPECT_EQ(sizeOf(zip, "with-extra"), 5u);
  EXPECT_EQ(extract(zip, "with-extra"), "extra");
  EXPECT_EQ(extract(zip, "plain"), "plain!");
}

TEST_F(ZipFileTest, RejectsArchivesWithoutAnEndOfCentralDirectoryRecord) {
  Storage.setFile(path, std::vector<uint8_t>(64, 0));
  ZipFile zip(path);
  size_t size = 0;
  EXPECT_FALSE(zip.getInflatedFileSize("anything", &size));

  Storage.setFile(path, std::vector<uint8_t>(8, 'P'));
  ZipFile tiny(path);
  EXPECT_FALSE(tiny.getInflatedFileSize("anything", &size));
}

TEST_F(ZipFileTest, SupportsArchiveCommentsWithinExistingScanLimit) {
  for (size_t length : {1u, 21u, 22u, 1002u}) {
    ZipBuilder builder;
    builder.addStored("content", std::string(2048, 'a'));
    install(builder, std::string(length, 'c'));
    ZipFile zip(path);
    EXPECT_EQ(sizeOf(zip, "content"), 2048u) << length;
  }
  ZipBuilder builder;
  builder.addStored("content", std::string(2048, 'a'));
  install(builder, std::string(1003, 'c'));
  ZipFile tooLong(path);
  size_t size = 0;
  EXPECT_FALSE(tooLong.getInflatedFileSize("content", &size));
}

}  // namespace

TEST_F(ZipFileTest, SharedArchiveRestartMatchesFreshDuplicateSelectionAndPropagatesFailures) {
  ZipBuilder builder;
  builder.addStored("duplicate", "first").addStored("marker", "x").addStored("duplicate", "second");
  install(builder);
  ZipFile zip(path);
  ASSERT_TRUE(zip.open());
  size_t size = 0;
  ASSERT_TRUE(zip.getInflatedFileSize("marker", &size));
  zip.restartMemberSearch();
  ASSERT_TRUE(zip.getInflatedFileSize("duplicate", &size));
  EXPECT_EQ(size, 5u);
  VectorSink sink;
  ASSERT_TRUE(zip.readFileToStream("duplicate", sink, 8));
  EXPECT_EQ(sink.text(), "first");
  EXPECT_EQ(Storage.openCount, 1);

  zip.restartMemberSearch();
  HalFile::failReadCall = HalFile::readCalls + 1;
  EXPECT_FALSE(zip.getInflatedFileSize("duplicate", &size));
  HalFile::failReadCall = 0;
  zip.restartMemberSearch();
  ASSERT_TRUE(zip.getInflatedFileSize("duplicate", &size));
  EXPECT_EQ(size, 5u);
  HalFile::failNextClose = true;
  EXPECT_FALSE(zip.close());
}

TEST_F(ZipFileTest, ProbeMembersReturnsExactUniqueMissingAndAmbiguousResults) {
  ZipBuilder builder;
  builder.addStored("OPS/font.ttf", "font").addStored("OPS/dup.ttf", "one").addStored("OPS/dup.ttf", "two")
      .withDigitalSignature("signature");
  install(builder);
  ZipFile zip(path);
  const std::string_view names[] = {"OPS/font.ttf", "OPS/missing.ttf", "OPS/dup.ttf", "OPS/font.ttf"};
  ZipFile::MemberResult results[4]{};
  ASSERT_EQ(zip.probeMembers(names, 4, results), ZipFile::ProbeStatus::Complete);
  EXPECT_EQ(results[0].state, ZipFile::MemberState::Found);
  EXPECT_EQ(results[0].uncompressedSize, 4u);
  EXPECT_EQ(results[0].crc32, 0u);
  EXPECT_EQ(results[1].state, ZipFile::MemberState::Missing);
  EXPECT_EQ(results[2].state, ZipFile::MemberState::Ambiguous);
  EXPECT_EQ(results[2].uncompressedSize, 0u);
  EXPECT_EQ(results[2].crc32, 0u);
  EXPECT_EQ(results[3].state, ZipFile::MemberState::Found);
  EXPECT_EQ(Storage.openCount, 1);
}

TEST_F(ZipFileTest, ProbeMembersZeroAndInvalidRequestsNeverOpenArchiveOrChangeResults) {
  Storage.setFile(path, {});
  ZipFile zip(path);
  ZipFile::MemberResult result{ZipFile::MemberState::Found, 77, 88};
  EXPECT_EQ(zip.probeMembers(nullptr, 0, nullptr), ZipFile::ProbeStatus::Complete);
  const std::string_view badNames[] = {"", "/font.ttf", "../font.ttf", "OPS/./font.ttf", "OPS//font.ttf",
                                       "font\\name.ttf", std::string_view("a\0b", 3)};
  for (const auto bad : badNames) {
    EXPECT_EQ(zip.probeMembers(&bad, 1, &result), ZipFile::ProbeStatus::InvalidRequest);
    EXPECT_EQ(result.state, ZipFile::MemberState::Found);
    EXPECT_EQ(result.uncompressedSize, 77u);
    EXPECT_EQ(result.crc32, 88u);
  }
  EXPECT_EQ(zip.probeMembers(nullptr, 1, &result), ZipFile::ProbeStatus::InvalidRequest);
  EXPECT_EQ(zip.probeMembers(nullptr, 33, &result), ZipFile::ProbeStatus::InvalidRequest);
  EXPECT_EQ(Storage.openCount, 0);
}

TEST_F(ZipFileTest, ProbeMembersFailsClosedAfterEarlierMatchOnMalformedDirectory) {
  ZipBuilder builder;
  builder.addStored("font.ttf", "font").addStored("other", "text");
  auto bytes = builder.build();
  const size_t secondHeader = builder.centralDirOffset + 46 + strlen("font.ttf");
  bytes[secondHeader] ^= 1;
  Storage.setFile(path, bytes);
  ZipFile zip(path);
  const std::string_view name = "font.ttf";
  ZipFile::MemberResult result{ZipFile::MemberState::Ambiguous, 42, 43};
  EXPECT_EQ(zip.probeMembers(&name, 1, &result), ZipFile::ProbeStatus::Unavailable);
  EXPECT_EQ(result.state, ZipFile::MemberState::Ambiguous);
  EXPECT_EQ(result.uncompressedSize, 42u);
  EXPECT_EQ(result.crc32, 43u);
  bytes = builder.build();
  bytes[bytes.size() - 12] = 1; bytes[bytes.size() - 11] = 0;
  Storage.setFile(path, bytes);
  EXPECT_EQ(zip.probeMembers(&name, 1, &result), ZipFile::ProbeStatus::Unavailable);
  EXPECT_EQ(result.uncompressedSize, 42u);
}

TEST_F(ZipFileTest, ProbeMembersPropagatesEveryReadSeekShortReadAndCloseFailure) {
  ZipBuilder builder;
  for (int i = 0; i < 30; ++i) builder.addStored("OPS/chapter" + std::to_string(i), "x");
  builder.addStored("OPS/font.ttf", "font");
  const auto bytes = builder.build();
  const std::string_view names[] = {"OPS/font.ttf", "OPS/missing.ttf"};
  Storage.setFile(path, bytes);
  ZipFile baseline(path);
  ZipFile::MemberResult result[2]{};
  ASSERT_EQ(baseline.probeMembers(names, 2, result), ZipFile::ProbeStatus::Complete);
  const size_t reads = HalFile::readCalls, seeks = HalFile::seekCalls;
  const auto unchanged = [&] {
    EXPECT_EQ(result[0].state, ZipFile::MemberState::Ambiguous);
    EXPECT_EQ(result[0].uncompressedSize, 91u);
    EXPECT_EQ(result[1].crc32, 93u);
  };
  const auto seed = [&] {
    result[0] = {ZipFile::MemberState::Ambiguous, 91, 92};
    result[1] = {ZipFile::MemberState::Found, 94, 93};
  };
  for (size_t i = 1; i <= reads; ++i) {
    Storage.setFile(path, bytes); seed(); HalFile::failReadCall = i;
    ZipFile failed(path);
    EXPECT_EQ(failed.probeMembers(names, 2, result), ZipFile::ProbeStatus::Unavailable) << i;
    unchanged();
    Storage.setFile(path, bytes); seed(); HalFile::shortReadCall = i;
    ZipFile truncated(path);
    EXPECT_EQ(truncated.probeMembers(names, 2, result), ZipFile::ProbeStatus::Unavailable) << i;
    unchanged();
  }
  for (size_t i = 1; i <= seeks; ++i) {
    Storage.setFile(path, bytes); seed(); HalFile::failSeekCall = i;
    ZipFile failed(path);
    EXPECT_EQ(failed.probeMembers(names, 2, result), ZipFile::ProbeStatus::Unavailable) << i;
    unchanged();
  }
  Storage.setFile(path, bytes); seed(); HalFile::failNextClose = true;
  ZipFile failedClose(path);
  EXPECT_EQ(failedClose.probeMembers(names, 2, result), ZipFile::ProbeStatus::Unavailable);
  unchanged();
}

TEST_F(ZipFileTest, ProbeMembersHandlesLongArchiveCommentAndZip64EntrySize) {
  std::string extra;
  extra.push_back(1); extra.push_back(0); extra.push_back(8); extra.push_back(0);
  const uint64_t actualSize = uint64_t(UINT32_MAX) + 123;
  for (unsigned i = 0; i < 8; ++i) extra.push_back(static_cast<char>(actualSize >> (8 * i)));
  ZipBuilder builder;
  builder.addStored("OPS/font.ttf", "font", extra);
  auto bytes = builder.build();
  std::fill_n(bytes.begin() + builder.centralDirOffset + 24, 4, 0xff);
  const std::string comment(4096, 'z');
  bytes[bytes.size() - 2] = 0; bytes[bytes.size() - 1] = 16;
  bytes.insert(bytes.end(), comment.begin(), comment.end());
  Storage.setFile(path, bytes);
  ZipFile zip(path);
  const std::string_view name = "OPS/font.ttf";
  ZipFile::MemberResult result;
  ASSERT_EQ(zip.probeMembers(&name, 1, &result), ZipFile::ProbeStatus::Complete);
  EXPECT_EQ(result.state, ZipFile::MemberState::Found);
  EXPECT_EQ(result.uncompressedSize, actualSize);
  // Truncated ZIP64 extra content cannot be treated as an absent face.
  bytes[builder.centralDirOffset + 46 + strlen("OPS/font.ttf") + 2] = 7;
  Storage.setFile(path, bytes);
  EXPECT_EQ(zip.probeMembers(&name, 1, &result), ZipFile::ProbeStatus::Unavailable);
}

TEST_F(ZipFileTest, ProbeMembersChecksRealZip64DirectoryAndFullCount) {
  ZipBuilder builder;
  for (int i = 0; i < 65535; ++i) builder.addStored("x" + std::to_string(i), "");
  builder.addStored("OPS/font.ttf", "font");
  auto bytes = builder.build();
  const size_t oldEnd = bytes.size() - 22;
  const uint32_t directorySize = static_cast<uint32_t>(oldEnd - builder.centralDirOffset);
  std::vector<uint8_t> records;
  const auto put64 = [&](uint64_t value) {
    putLe32(records, static_cast<uint32_t>(value)); putLe32(records, static_cast<uint32_t>(value >> 32));
  };
  putLe32(records, 0x06064b50); put64(44); putLe16(records, 45); putLe16(records, 45);
  putLe32(records, 0); putLe32(records, 0); put64(65536); put64(65536);
  put64(directorySize); put64(builder.centralDirOffset);
  putLe32(records, 0x07064b50); putLe32(records, 0); put64(oldEnd); putLe32(records, 1);
  bytes.insert(bytes.begin() + oldEnd, records.begin(), records.end());
  const size_t end = bytes.size() - 22;
  std::fill_n(bytes.begin() + end + 8, 12, 0xff);  // Counts, directory size and offset use ZIP64.
  Storage.setFile(path, bytes);
  ZipFile zip(path);
  const std::string_view names[] = {"OPS/font.ttf", "OPS/missing.ttf"};
  ZipFile::MemberResult result[2]{};
  ASSERT_EQ(zip.probeMembers(names, 2, result), ZipFile::ProbeStatus::Complete);
  EXPECT_EQ(result[0].state, ZipFile::MemberState::Found);
  EXPECT_EQ(result[0].uncompressedSize, 4u);
  EXPECT_EQ(result[1].state, ZipFile::MemberState::Missing);
  bytes[oldEnd + 32] = 1;  // A false 64-bit entry count is not evidence of absence.
  Storage.setFile(path, bytes);
  result[1] = {ZipFile::MemberState::Found, 91, 92};
  EXPECT_EQ(zip.probeMembers(names, 2, result), ZipFile::ProbeStatus::Unavailable);
  EXPECT_EQ(result[1].uncompressedSize, 91u);
}

TEST_F(ZipFileTest, ProbeMembersAcceptsExactZip32EntryCountLimit) {
  ZipBuilder builder;
  for (int i = 0; i < 65534; ++i) builder.addStored("x" + std::to_string(i), "");
  builder.addStored("OPS/font.ttf", "font");
  install(builder);
  ZipFile zip(path);
  const std::string_view names[] = {"OPS/font.ttf", "OPS/missing.ttf"};
  ZipFile::MemberResult result[2]{};
  ASSERT_EQ(zip.probeMembers(names, 2, result), ZipFile::ProbeStatus::Complete);
  EXPECT_EQ(result[0].state, ZipFile::MemberState::Found);
  EXPECT_EQ(result[1].state, ZipFile::MemberState::Missing);
}

TEST_F(ZipFileTest, ProbeMembersHandlesMaximumRequestsAndYieldsForEachEntry) {
  ZipBuilder builder;
  for (int i = 0; i < 50; ++i) builder.addStored("f" + std::to_string(i), "x");
  install(builder);
  std::string owned[ZipFile::MAX_PROBE_MEMBERS];
  std::string_view names[ZipFile::MAX_PROBE_MEMBERS];
  ZipFile::MemberResult results[ZipFile::MAX_PROBE_MEMBERS];
  for (size_t i = 0; i < ZipFile::MAX_PROBE_MEMBERS; ++i) {
    owned[i] = "f" + std::to_string(i);
    names[i] = owned[i];
  }
  size_t yields = 0;
  ZipFile zip(path);
  ASSERT_EQ(zip.probeMembers(names, ZipFile::MAX_PROBE_MEMBERS, results,
                             [](void* context) { ++*static_cast<size_t*>(context); }, &yields),
            ZipFile::ProbeStatus::Complete);
  EXPECT_EQ(yields, 50u);
  for (const auto& result : results) EXPECT_EQ(result.state, ZipFile::MemberState::Found);
}

TEST_F(ZipFileTest, ProbeMembersRejectsMalformedExtraOnlyForRequestedName) {
  const std::string extra("\x34\x12\x03\0abc", 7);
  ZipBuilder builder;
  builder.addStored("font.ttf", "font").addStored("other", "other", extra);
  auto bytes = builder.build();
  const size_t secondExtra = builder.centralDirOffset + 46 + strlen("font.ttf") + 46 + strlen("other");
  bytes[secondExtra + 2] = 4;  // The field's declared payload extends beyond its containing record.
  Storage.setFile(path, bytes);
  ZipFile zip(path);
  const std::string_view name = "font.ttf";
  ZipFile::MemberResult result{ZipFile::MemberState::Ambiguous, 77, 88};
  EXPECT_EQ(zip.probeMembers(&name, 1, &result), ZipFile::ProbeStatus::Complete);
  EXPECT_EQ(result.state, ZipFile::MemberState::Found);
  const std::string_view malformed = "other";
  result = {ZipFile::MemberState::Ambiguous, 77, 88};
  EXPECT_EQ(zip.probeMembers(&malformed, 1, &result), ZipFile::ProbeStatus::Unavailable);
  EXPECT_EQ(result.uncompressedSize, 77u);
}

TEST_F(ZipFileTest, ProbeMembersAllocationFailurePreservesResultsWithoutOpeningArchive) {
  Storage.setFile(path, {});
  ZipFile zip(path);
  const std::string_view name = "OPS/font.ttf";
  ZipFile::MemberResult result{ZipFile::MemberState::Found, 77, 88};
  failNextProbeAllocation = true;
  EXPECT_EQ(zip.probeMembers(&name, 1, &result), ZipFile::ProbeStatus::Unavailable);
  EXPECT_FALSE(failNextProbeAllocation);
  EXPECT_EQ(Storage.openCount, 0);
  EXPECT_EQ(result.state, ZipFile::MemberState::Found);
  EXPECT_EQ(result.uncompressedSize, 77u);
  EXPECT_EQ(result.crc32, 88u);
}

TEST_F(ZipFileTest, ProbedExtractionChecksContentNamesAndClose) {
  const std::string name = "fonts/sample.ttf";
  const std::string content = "checked publisher bytes";
  ZipBuilder builder;
  builder.addStored(name, content);
  auto archive = builder.build();
  const uint32_t crc = testCrc(0, reinterpret_cast<const uint8_t*>(content.data()), content.size());
  const auto set32 = [](std::vector<uint8_t>& bytes, size_t offset, uint32_t value) {
    for (size_t i = 0; i < 4; ++i) bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
  };
  set32(archive, 14, crc);
  set32(archive, builder.centralDirOffset + 16, crc);
  Storage.setFile(path, archive);
  const std::string_view names[] = {name};
  struct Context { VectorSink output; bool read = false; };
  const auto visit = [](void* raw, ZipFile::MemberSession& session) {
    auto& context = *static_cast<Context*>(raw);
    if (!session.result(0) || session.result(0)->state != ZipFile::MemberState::Found) return false;
    context.read = session.read(0, context.output, 8);
    return context.read;
  };
  ZipFile zip(path);
  Context successful;
  EXPECT_EQ(zip.withProbedMembers(names, 1, visit, &successful), ZipFile::ProbeStatus::Complete);
  EXPECT_EQ(successful.output.text(), content);
  EXPECT_EQ(Storage.openCount, 1);

  Storage.setFile(path, archive);
  Context closeFailure;
  const auto failClose = [](void* raw, ZipFile::MemberSession& session) {
    auto& context = *static_cast<Context*>(raw);
    context.read = session.read(0, context.output, 8);
    HalFile::failNextClose = true;
    return context.read;
  };
  EXPECT_EQ(zip.withProbedMembers(names, 1, failClose, &closeFailure), ZipFile::ProbeStatus::Unavailable);
  EXPECT_TRUE(closeFailure.read);  // Bytes remain staged: caller must discard them.

  auto corrupt = archive;
  corrupt[30 + name.size()] ^= 1;
  Storage.setFile(path, corrupt);
  Context badCrc;
  EXPECT_EQ(zip.withProbedMembers(names, 1, visit, &badCrc), ZipFile::ProbeStatus::Unavailable);
  EXPECT_FALSE(badCrc.read);

  auto wrongLocalName = archive;
  wrongLocalName[30] ^= 1;
  Storage.setFile(path, wrongLocalName);
  Context badName;
  EXPECT_EQ(zip.withProbedMembers(names, 1, visit, &badName), ZipFile::ProbeStatus::Unavailable);
  EXPECT_FALSE(badName.read);
}

TEST_F(ZipFileTest, ProbedExtractionRejectsBudgetAndStickyReadFailures) {
  ZipBuilder builder;
  builder.addStored("face.ttf", "font");
  auto archive = builder.build();
  const auto crc = testCrc(0, reinterpret_cast<const uint8_t*>("font"), 4);
  for (size_t i = 0; i < 4; ++i) {
    archive[14 + i] = static_cast<uint8_t>(crc >> (8 * i));
    archive[builder.centralDirOffset + 16 + i] = static_cast<uint8_t>(crc >> (8 * i));
  }
  Storage.setFile(path, archive);
  const std::string_view names[] = {"face.ttf"};
  const auto visitor = [](void*, ZipFile::MemberSession& session) {
    VectorSink sink;
    EXPECT_FALSE(session.read(0, sink, ZipFile::MAX_PROBED_CHUNK_BYTES + 1));
    EXPECT_FALSE(session.read(0, sink, 4));
    return true;  // A callback cannot override the failed read.
  };
  ZipFile zip(path);
  EXPECT_EQ(zip.withProbedMembers(names, 1, visitor, nullptr), ZipFile::ProbeStatus::Unavailable);
  EXPECT_EQ(Storage.openCount, 1);
}

TEST_F(ZipFileTest, ProbedExtractionAcceptsCheckedDescriptorsAndSmallZip64Members) {
  const std::string name = "font.ttf", content = "font";
  const auto crc = testCrc(0, reinterpret_cast<const uint8_t*>(content.data()), content.size());
  const auto set32 = [](std::vector<uint8_t>& bytes, size_t offset, uint32_t value) {
    for (size_t i = 0; i < 4; ++i) bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
  };
  const auto extract = [&](const std::vector<uint8_t>& bytes) {
    Storage.setFile(path, bytes);
    ZipFile zip(path);
    VectorSink sink;
    const std::string_view names[] = {name};
    const auto visit = [](void* raw, ZipFile::MemberSession& session) {
      return session.read(0, *static_cast<VectorSink*>(raw), 4);
    };
    const auto status = zip.withProbedMembers(names, 1, visit, &sink);
    if (status == ZipFile::ProbeStatus::Complete) EXPECT_EQ(sink.text(), content);
    return status;
  };
  for (bool signedDescriptor : {false, true}) {
    for (bool wide : {false, true}) {
      ZipBuilder builder;
      builder.addStored(name, content);
      auto bytes = builder.build();
      const size_t oldCentral = builder.centralDirOffset;
      std::vector<uint8_t> descriptor;
      if (signedDescriptor) putLe32(descriptor, 0x08074b50);
      putLe32(descriptor, crc); putLe32(descriptor, 4);
      if (wide) putLe32(descriptor, 0);
      putLe32(descriptor, 4);
      if (wide) putLe32(descriptor, 0);
      bytes.insert(bytes.begin() + oldCentral, descriptor.begin(), descriptor.end());
      const size_t central = oldCentral + descriptor.size();
      bytes[6] |= 8; bytes[central + 8] |= 8;
      set32(bytes, 14, 0); set32(bytes, 18, 0); set32(bytes, 22, 0);
      set32(bytes, central + 16, crc);
      set32(bytes, bytes.size() - 6, static_cast<uint32_t>(central));
      EXPECT_EQ(extract(bytes), ZipFile::ProbeStatus::Complete);
      bytes[oldCentral + (signedDescriptor ? 4 : 0)] ^= 1;
      EXPECT_EQ(extract(bytes), ZipFile::ProbeStatus::Unavailable);
    }
  }
  std::string extra;
  extra.push_back(1); extra.push_back(0); extra.push_back(16); extra.push_back(0);
  for (int field = 0; field < 2; ++field) for (int i = 0; i < 8; ++i) extra.push_back(i == 0 ? 4 : 0);
  ZipBuilder builder;
  builder.addStored(name, content, extra);
  auto bytes = builder.build();
  const auto central = builder.centralDirOffset;
  set32(bytes, 14, crc); set32(bytes, 18, UINT32_MAX); set32(bytes, 22, UINT32_MAX);
  set32(bytes, central + 16, crc); set32(bytes, central + 20, UINT32_MAX); set32(bytes, central + 24, UINT32_MAX);
  EXPECT_EQ(extract(bytes), ZipFile::ProbeStatus::Complete);
  bytes[30 + name.size() + 4] = 5;  // Local ZIP64 uncompressed size differs.
  EXPECT_EQ(extract(bytes), ZipFile::ProbeStatus::Unavailable);
}

TEST_F(ZipFileTest, ProbedExtractionChecksDeflatedContentAndRejectsSelectedOversize) {
  ZipBuilder builder;
  builder.addDeflated("font.otf", DEFLATED_BYTES, static_cast<uint32_t>(DEFLATED_TEXT.size()));
  auto bytes = builder.build();
  const auto crc = testCrc(0, reinterpret_cast<const uint8_t*>(DEFLATED_TEXT.data()), DEFLATED_TEXT.size());
  for (size_t i = 0; i < 4; ++i) {
    bytes[14 + i] = static_cast<uint8_t>(crc >> (8 * i));
    bytes[builder.centralDirOffset + 16 + i] = static_cast<uint8_t>(crc >> (8 * i));
  }
  Storage.setFile(path, bytes);
  ZipFile zip(path);
  VectorSink sink;
  const std::string_view names[] = {"font.otf"};
  const auto visit = [](void* raw, ZipFile::MemberSession& session) {
    return session.read(0, *static_cast<VectorSink*>(raw), 32);
  };
  EXPECT_EQ(zip.withProbedMembers(names, 1, visit, &sink), ZipFile::ProbeStatus::Complete);
  EXPECT_EQ(sink.text(), DEFLATED_TEXT);
  ZipBuilder huge;
  huge.addStored("huge.ttf", std::string(ZipFile::MAX_PROBED_OUTPUT_BYTES + 1, 'x'));
  Storage.setFile(path, huge.build());
  ZipFile other(path);
  VectorSink unused;
  const std::string_view hugeName[] = {"huge.ttf"};
  EXPECT_EQ(other.withProbedMembers(hugeName, 1, visit, &unused), ZipFile::ProbeStatus::Unavailable);
  EXPECT_TRUE(unused.text().empty());
}

TEST_F(ZipFileTest, ProbedExtractionPropagatesEveryReadSeekAndVisitorFailure) {
  ZipBuilder builder;
  builder.addStored("font.ttf", "font");
  auto bytes = builder.build();
  const auto crc = testCrc(0, reinterpret_cast<const uint8_t*>("font"), 4);
  for (size_t i = 0; i < 4; ++i) {
    bytes[14 + i] = static_cast<uint8_t>(crc >> (8 * i));
    bytes[builder.centralDirOffset + 16 + i] = static_cast<uint8_t>(crc >> (8 * i));
  }
  const std::string_view names[] = {"font.ttf"};
  const auto visit = [](void*, ZipFile::MemberSession& session) {
    VectorSink sink;
    return session.read(0, sink, 4);
  };
  Storage.setFile(path, bytes);
  ZipFile baseline(path);
  ASSERT_EQ(baseline.withProbedMembers(names, 1, visit, nullptr), ZipFile::ProbeStatus::Complete);
  const size_t reads = HalFile::readCalls, seeks = HalFile::seekCalls;
  for (size_t i = 1; i <= reads; ++i) {
    Storage.setFile(path, bytes);
    HalFile::failReadCall = i;
    ZipFile failed(path);
    EXPECT_EQ(failed.withProbedMembers(names, 1, visit, nullptr), ZipFile::ProbeStatus::Unavailable) << i;
  }
  for (size_t i = 1; i <= seeks; ++i) {
    Storage.setFile(path, bytes);
    HalFile::failSeekCall = i;
    ZipFile failed(path);
    EXPECT_EQ(failed.withProbedMembers(names, 1, visit, nullptr), ZipFile::ProbeStatus::Unavailable) << i;
  }
  Storage.setFile(path, bytes);
  ZipFile declined(path);
  const auto reject = [](void*, ZipFile::MemberSession&) { return false; };
  EXPECT_EQ(declined.withProbedMembers(names, 1, reject, nullptr), ZipFile::ProbeStatus::Unavailable);
  EXPECT_FALSE(declined.isOpen());
}

TEST_F(ZipFileTest, ProbedExtractionRejectsTrailingDeflateAndExcessCompressedInput) {
  const auto crc = testCrc(0, reinterpret_cast<const uint8_t*>(DEFLATED_TEXT.data()), DEFLATED_TEXT.size());
  const auto makeArchive = [&](std::vector<uint8_t> data) {
    ZipBuilder builder;
    builder.addDeflated("font.otf", data, static_cast<uint32_t>(DEFLATED_TEXT.size()));
    auto bytes = builder.build();
    for (size_t i = 0; i < 4; ++i) {
      bytes[14 + i] = static_cast<uint8_t>(crc >> (8 * i));
      bytes[builder.centralDirOffset + 16 + i] = static_cast<uint8_t>(crc >> (8 * i));
    }
    return bytes;
  };
  const auto visit = [](void* raw, ZipFile::MemberSession& session) {
    return session.read(0, *static_cast<VectorSink*>(raw), 4096);
  };
  const std::string_view names[] = {"font.otf"};
  auto extra = DEFLATED_BYTES;
  extra.insert(extra.end(), {0x13, 0x37, 0x42});
  Storage.setFile(path, makeArchive(extra));
  ZipFile zip(path);
  VectorSink sink;
  EXPECT_EQ(zip.withProbedMembers(names, 1, visit, &sink), ZipFile::ProbeStatus::Unavailable);
  // Preserve the established behavior for unrelated existing ZIP callers.
  VectorSink oldPath;
  EXPECT_TRUE(zip.readFileToStream("font.otf", oldPath, 4096));
  EXPECT_EQ(oldPath.text(), DEFLATED_TEXT);

  extra.resize(9000, 0);  // Some trailing input remains beyond the first fill.
  Storage.setFile(path, makeArchive(extra));
  ZipFile unfilled(path);
  VectorSink unread;
  EXPECT_EQ(unfilled.withProbedMembers(names, 1, visit, &unread), ZipFile::ProbeStatus::Unavailable);

  extra.resize(ZipFile::MAX_PROBED_INPUT_BYTES + 1, 0);
  Storage.setFile(path, makeArchive(extra));
  ZipFile oversized(path);
  VectorSink untouched;
  EXPECT_EQ(oversized.withProbedMembers(names, 1, visit, &untouched), ZipFile::ProbeStatus::Unavailable);
  EXPECT_TRUE(untouched.text().empty());
}

TEST_F(ZipFileTest, ProbedExtractionLimitsAggregateBytesAcrossMembers) {
  const std::string firstName = "one.ttf", secondName = "two.ttf";
  const std::string content(1024 * 1024 + 1, 'f');
  ZipBuilder builder;
  builder.addStored(firstName, content).addStored(secondName, content);
  auto archive = builder.build();
  const auto crc = testCrc(0, reinterpret_cast<const uint8_t*>(content.data()), content.size());
  const size_t secondLocal = 30 + firstName.size() + content.size();
  const size_t secondCentral = builder.centralDirOffset + 46 + firstName.size();
  for (size_t i = 0; i < 4; ++i) {
    const auto byte = static_cast<uint8_t>(crc >> (8 * i));
    archive[14 + i] = byte;
    archive[secondLocal + 14 + i] = byte;
    archive[builder.centralDirOffset + 16 + i] = byte;
    archive[secondCentral + 16 + i] = byte;
  }
  Storage.setFile(path, std::move(archive));
  ZipFile zip(path);
  const std::string_view names[] = {firstName, secondName};
  struct Context { VectorSink first, second; bool firstOk = false, secondOk = true; } context;
  const auto visit = [](void* raw, ZipFile::MemberSession& session) {
    auto& context = *static_cast<Context*>(raw);
    context.firstOk = session.read(0, context.first);
    context.secondOk = session.read(1, context.second);
    return true;  // A sticky failure rejects the entire staged batch.
  };
  EXPECT_EQ(zip.withProbedMembers(names, 2, visit, &context), ZipFile::ProbeStatus::Unavailable);
  EXPECT_TRUE(context.firstOk);
  EXPECT_FALSE(context.secondOk);
  EXPECT_EQ(context.first.text().size(), content.size());
  EXPECT_TRUE(context.second.text().empty());
}

TEST_F(ZipFileTest, ProbedExtractionDetectsSelectedRecordOrPayloadChangesAfterScan) {
  const std::string name = "face.ttf";
  ZipBuilder builder;
  builder.addStored(name, "font");
  auto archive = builder.build();
  const auto crc = testCrc(0, reinterpret_cast<const uint8_t*>("font"), 4);
  for (size_t i = 0; i < 4; ++i) {
    archive[14 + i] = static_cast<uint8_t>(crc >> (8 * i));
    archive[builder.centralDirOffset + 16 + i] = static_cast<uint8_t>(crc >> (8 * i));
  }
  const std::string_view names[] = {name};
  for (const size_t offset : {size_t(builder.centralDirOffset) + 46, size_t(30), size_t(30 + name.size())}) {
    auto modified = archive;
    modified[offset] ^= 1;
    Storage.setFile(path, archive);
    ZipFile zip(path);
    struct Context { const std::string* path; std::vector<uint8_t>* modified; VectorSink sink; } context{&path, &modified, {}};
    const auto visit = [](void* raw, ZipFile::MemberSession& session) {
      auto& context = *static_cast<Context*>(raw);
      // Simulates an external non-cooperating writer changing the member after
      // the scan; such writers are outside the firmware mutex guarantee.
      Storage.setFile(*context.path, *context.modified);
      return session.read(0, context.sink);
    };
    EXPECT_EQ(zip.withProbedMembers(names, 1, visit, &context), ZipFile::ProbeStatus::Unavailable) << offset;
  }
}

namespace {
struct BatchTestOps {
  size_t inspections = 0;
  size_t hashes = 0;
  bool unavailable = false;
  bool failClose = false;
  static publisherFontBatch::Inspection inspect(void* raw, const uint8_t* bytes, size_t size) {
    auto& self = *static_cast<BatchTestOps*>(raw);
    ++self.inspections;
    if (self.failClose) HalFile::failNextClose = true;
    if (self.unavailable) return publisherFontBatch::Inspection::Unavailable;
    if (size >= 4 && bytes[0] == 0 && bytes[1] == 1 && bytes[2] == 0 && bytes[3] == 0)
      return publisherFontBatch::Inspection::Supported;
    return publisherFontBatch::Inspection::Unsupported;
  }
  static bool hash(void* raw, const uint8_t* bytes, size_t size, publisherFontManifest::Digest& digest) {
    auto& self = *static_cast<BatchTestOps*>(raw);
    ++self.hashes;
    const uint32_t crc = testCrc(0, bytes, static_cast<uint32_t>(size));
    for (size_t i = 0; i < digest.size(); ++i) digest[i] = static_cast<uint8_t>(crc >> ((i % 4) * 8));
    return true;  // A deterministic test double, not the production SHA-256 callback.
  }
  publisherFontBatch::Operations operations() { return {this, inspect, hash}; }
};

std::vector<uint8_t> batchArchive(const std::vector<std::pair<std::string, std::string>>& files) {
  ZipBuilder builder;
  for (const auto& file : files) builder.addStored(file.first, file.second);
  auto archive = builder.build();
  size_t local = 0, central = builder.centralDirOffset;
  for (const auto& file : files) {
    const uint32_t crc = testCrc(0, reinterpret_cast<const uint8_t*>(file.second.data()), file.second.size());
    for (size_t i = 0; i < 4; ++i) {
      archive[local + 14 + i] = static_cast<uint8_t>(crc >> (8 * i));
      archive[central + 16 + i] = static_cast<uint8_t>(crc >> (8 * i));
    }
    local += 30 + file.first.size() + file.second.size();
    central += 46 + file.first.size();
  }
  return archive;
}
std::string realFontFixture() {
  std::ifstream input(std::string(PUBLISHER_TEST_ROOT) + "/lib/EpdFont/builtinFonts/source/NotoSerif/NotoSerif-Regular.ttf",
                      std::ios::binary);
  return {std::istreambuf_iterator<char>(input), {}};
}
const publisherFontManifest::Generation batchGeneration = {1, 2, 3, 4};
publisherFontManifest::Plan batchPlan(uint64_t families, uint8_t styles) {
  publisherFontManifest::Plan plan;
  EXPECT_TRUE(publisherFontManifest::Plan::fromMasks(families, styles, plan));
  return plan;
}
struct RestoreZipHeap {
  ~RestoreZipHeap() { zipTestHeapFree = zipTestLargestBlock = 380 * 1024; }
};
}  // namespace

TEST_F(ZipFileTest, PublisherBatchFallsThroughMissingFamilyAndReadsRealFontOnce) {
  RestoreZipHeap restore;
  zipTestHeapFree = zipTestLargestBlock = 8 * 1024 * 1024;
  const auto font = realFontFixture();
  ASSERT_GT(font.size(), 1000u);
  Storage.setFile(path, batchArchive({{"font.ttf", font}}));
  PublisherFontTable table;
  uint8_t first = 0, second = 0, choice = 0;
  ASSERT_EQ(table.internFamily("Missing", first), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.internFamily("Available", second), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(first, 0, {}, "missing.ttf", 400), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(second, 0, {}, "font.ttf", 400), PublisherFontTable::Result::Ok);
  const uint8_t alternatives[] = {first, second};
  ASSERT_EQ(table.internChoice(alternatives, 2, choice), PublisherFontTable::Result::Ok);
  BatchTestOps ops;
  std::unique_ptr<publisherFontBatch::Batch> batch;
  ZipFile zip(path);
  size_t yields = 0;
  const auto yield = [](void* raw) { ++*static_cast<size_t*>(raw); };
  ASSERT_EQ(publisherFontBatch::Batch::prepare(zip, table, batchPlan(3, 0x0f), batchGeneration, 0, ops.operations(), batch, yield, &yields),
            publisherFontBatch::Status::Ready);
  ASSERT_NE(batch, nullptr);
  EXPECT_GE(yields, font.size() / ZipFile::MAX_PROBED_CHUNK_BYTES);
  EXPECT_EQ(Storage.openCount, 1);
  EXPECT_EQ(ops.inspections, 1u);
  EXPECT_EQ(ops.hashes, 1u);
  EXPECT_EQ(batch->residentBytes(), font.size());
  ASSERT_NE(batch->selectedBytes(batchGeneration, second, 0).bytes, nullptr);
  EXPECT_EQ(batch->selectedBytes(batchGeneration, second, 0).size, font.size());
  EXPECT_EQ(std::memcmp(batch->selectedBytes(batchGeneration, second, 0).bytes, font.data(), font.size()), 0);
  const auto selected = publisherFontSelection::select(table, 0, choice, [&](uint8_t family) {
    for (size_t i = 0; i < batch->manifest().size(); ++i) {
      const auto& item = batch->manifest()[i];
      if (item.family == family && item.style == 0)
        return item.face == publisherFontManifest::NO_FACE ? publisherFontSelection::Attempt::Missing
                                                          : publisherFontSelection::Attempt::Ready;
    }
    return publisherFontSelection::Attempt::Unavailable;
  });
  EXPECT_EQ(selected.status, publisherFontSelection::Status::Selected);
  EXPECT_EQ(selected.family, second);
}

TEST_F(ZipFileTest, PublisherBatchSkipsMalformedFaceAndKeepsOldBytesOnTransientFailure) {
  RestoreZipHeap restore;
  zipTestHeapFree = zipTestLargestBlock = 8 * 1024 * 1024;
  const auto font = realFontFixture();
  ASSERT_GT(font.size(), 1000u);
  Storage.setFile(path, batchArchive({{"broken.ttf", "not a font"}, {"font.ttf", font}}));
  PublisherFontTable table;
  uint8_t first = 0, second = 0;
  ASSERT_EQ(table.internFamily("Broken", first), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.internFamily("Available", second), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(first, 0, {}, "broken.ttf", 400), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(second, 0, {}, "font.ttf", 400), PublisherFontTable::Result::Ok);
  BatchTestOps ops;
  std::unique_ptr<publisherFontBatch::Batch> old;
  ZipFile zip(path);
  ASSERT_EQ(publisherFontBatch::Batch::prepare(zip, table, batchPlan(3, 0x0f), batchGeneration, 0, ops.operations(), old), publisherFontBatch::Status::Ready);
  ASSERT_NE(old->selectedBytes(batchGeneration, second, 0).bytes, nullptr);
  EXPECT_EQ(ops.inspections, 2u);
  EXPECT_EQ(ops.hashes, 1u);
  ASSERT_EQ(old->manifest().size(), 8u);
  EXPECT_EQ(old->manifest()[0].face, publisherFontManifest::NO_FACE);
  std::unique_ptr<publisherFontBatch::Batch> replacement;
  ops.unavailable = true;
  EXPECT_EQ(publisherFontBatch::Batch::prepare(zip, table, batchPlan(3, 0x0f), batchGeneration, old->residentBytes(), ops.operations(), replacement),
            publisherFontBatch::Status::Unavailable);
  EXPECT_EQ(replacement, nullptr);
  ASSERT_NE(old->selectedBytes(batchGeneration, second, 0).bytes, nullptr);
  EXPECT_EQ(std::memcmp(old->selectedBytes(batchGeneration, second, 0).bytes, font.data(), font.size()), 0);
  ops.unavailable = false;
  zipTestHeapFree = publisherFontBytes::PSRAM_HEADROOM;
  EXPECT_EQ(publisherFontBatch::Batch::prepare(zip, table, batchPlan(3, 0x0f), batchGeneration, old->residentBytes(), ops.operations(), replacement),
            publisherFontBatch::Status::Unavailable);
  EXPECT_EQ(replacement, nullptr);
  ASSERT_NE(old->selectedBytes(batchGeneration, second, 0).bytes, nullptr);
}

TEST_F(ZipFileTest, PublisherBatchDiscardsStagedFontOnArchiveCloseFailure) {
  RestoreZipHeap restore;
  zipTestHeapFree = zipTestLargestBlock = 8 * 1024 * 1024;
  const auto font = realFontFixture();
  ASSERT_GT(font.size(), 1000u);
  Storage.setFile(path, batchArchive({{"font.ttf", font}}));
  PublisherFontTable table;
  uint8_t family = 0;
  ASSERT_EQ(table.internFamily("Available", family), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 0, {}, "font.ttf", 400), PublisherFontTable::Result::Ok);
  BatchTestOps ops;
  ops.failClose = true;
  std::unique_ptr<publisherFontBatch::Batch> batch;
  ZipFile zip(path);
  EXPECT_EQ(publisherFontBatch::Batch::prepare(zip, table, batchPlan(1, 0x0f), batchGeneration, 0, ops.operations(), batch), publisherFontBatch::Status::Unavailable);
  EXPECT_EQ(batch, nullptr);
  EXPECT_FALSE(zip.isOpen());
}

TEST_F(ZipFileTest, PublisherBatchWithNoRequestedFamiliesSkipsArchiveAndAllocations) {
  PublisherFontTable table;
  uint8_t family = 0;
  ASSERT_EQ(table.internFamily("A", family), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 0, {}, "font.ttf", 400), PublisherFontTable::Result::Ok);
  Storage.setFile(path, {});
  ZipFile zip(path);
  std::unique_ptr<publisherFontBatch::Batch> batch;
  EXPECT_EQ(publisherFontBatch::Batch::prepare(zip, table, batchPlan(0, 0), batchGeneration, 0, {}, batch), publisherFontBatch::Status::NoFaces);
  EXPECT_EQ(batch, nullptr);
  EXPECT_EQ(Storage.openCount, 0);
  EXPECT_EQ(HalFile::readCalls, 0u);
}

TEST_F(ZipFileTest, PublisherBatchLoadsOnlyRequestedChapterStyles) {
  RestoreZipHeap restore;
  zipTestHeapFree = zipTestLargestBlock = 8 * 1024 * 1024;
  const auto font = realFontFixture();
  ASSERT_GT(font.size(), 1000u);
  Storage.setFile(path, batchArchive({{"regular.ttf", font}, {"bold.ttf", font}, {"italic.ttf", font}}));
  PublisherFontTable table;
  uint8_t family = 0;
  ASSERT_EQ(table.internFamily("A", family), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 0, {}, "regular.ttf", 400), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 1, {}, "bold.ttf", 700), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 2, {}, "italic.ttf", 400), PublisherFontTable::Result::Ok);
  BatchTestOps ops;
  std::unique_ptr<publisherFontBatch::Batch> batch;
  ZipFile zip(path);
  ASSERT_EQ(publisherFontBatch::Batch::prepare(zip, table, batchPlan(1, 1), batchGeneration, 0, ops.operations(), batch),
            publisherFontBatch::Status::Ready);
  ASSERT_EQ(batch->manifest().size(), 1u);
  EXPECT_EQ(batch->manifest()[0].style, 0);
  EXPECT_EQ(batch->manifest()[0].face, 0);
  EXPECT_EQ(batch->residentBytes(), font.size());
  EXPECT_EQ(ops.inspections, 1u);
  EXPECT_EQ(ops.hashes, 1u);
  EXPECT_EQ(batch->selectedBytes(batchGeneration, family, 1).bytes, nullptr);
  EXPECT_EQ(batch->selectedBytes(batchGeneration, family, 2).bytes, nullptr);
  batch.reset();
  BatchTestOps allOps;
  ASSERT_EQ(publisherFontBatch::Batch::prepare(zip, table, batchPlan(1, 0x0f), batchGeneration, 0, allOps.operations(), batch),
            publisherFontBatch::Status::Ready);
  EXPECT_EQ(batch->residentBytes(), 3 * font.size());
  EXPECT_EQ(allOps.inspections, 3u);
  EXPECT_EQ(allOps.hashes, 3u);
}

TEST_F(ZipFileTest, PublisherBatchTriesNextWeightAfterUnsupportedFaceInSameFamily) {
  RestoreZipHeap restore;
  zipTestHeapFree = zipTestLargestBlock = 8 * 1024 * 1024;
  const auto font = realFontFixture();
  ASSERT_GT(font.size(), 1000u);
  Storage.setFile(path, batchArchive({{"broken.ttf", "not a font"}, {"font.ttf", font}}));
  PublisherFontTable table;
  uint8_t family = 0;
  ASSERT_EQ(table.internFamily("A", family), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 0, {}, "broken.ttf", 400), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 0, {}, "font.ttf", 500), PublisherFontTable::Result::Ok);
  BatchTestOps ops;
  std::unique_ptr<publisherFontBatch::Batch> batch;
  ZipFile zip(path);
  ASSERT_EQ(publisherFontBatch::Batch::prepare(zip, table, batchPlan(1, 0x0f), batchGeneration, 0, ops.operations(), batch), publisherFontBatch::Status::Ready);
  ASSERT_NE(batch, nullptr);
  ASSERT_EQ(batch->manifest().size(), 4u);
  EXPECT_EQ(batch->manifest()[0].face, 1);
  EXPECT_EQ(ops.inspections, 2u);
  EXPECT_EQ(ops.hashes, 1u);
  EXPECT_EQ(batch->residentBytes(), font.size());
}

TEST_F(ZipFileTest, PublisherBatchHonorsPerFamilyStylesFromColdPlan) {
  RestoreZipHeap restore;
  zipTestHeapFree = zipTestLargestBlock = 8 * 1024 * 1024;
  const std::string font("\0\1\0\0x", 5);
  Storage.setFile(path, batchArchive({{"a.ttf", font}, {"ab.ttf", font}, {"b.ttf", font}, {"bi.ttf", font}}));
  PublisherFontTable table;
  uint8_t a = 0, b = 0;
  ASSERT_EQ(table.internFamily("A", a), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.internFamily("B", b), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(a, 0, {}, "a.ttf", 400), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(a, 1, {}, "ab.ttf", 700), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(b, 0, {}, "b.ttf", 400), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(b, 2, {}, "bi.ttf", 400), PublisherFontTable::Result::Ok);
  publisherFontManifest::Plan plan;
  ASSERT_TRUE(plan.add(a, 0));
  ASSERT_TRUE(plan.add(b, 2));
  BatchTestOps ops;
  std::unique_ptr<publisherFontBatch::Batch> batch;
  ZipFile zip(path);
  ASSERT_EQ(publisherFontBatch::Batch::prepare(zip, table, plan, batchGeneration, 0, ops.operations(), batch),
            publisherFontBatch::Status::Ready);
  ASSERT_EQ(batch->manifest().size(), 2u);
  EXPECT_EQ(batch->manifest()[0].face, 0);
  EXPECT_EQ(batch->manifest()[1].face, 3);
  EXPECT_EQ(ops.inspections, 2u);
  EXPECT_EQ(batch->residentBytes(), 2 * font.size());
  EXPECT_EQ(batch->selectedBytes(batchGeneration, a, 1).bytes, nullptr);
  EXPECT_EQ(batch->selectedBytes(batchGeneration, b, 0).bytes, nullptr);
}

TEST_F(ZipFileTest, PublisherBatchRejectsInconsistentColdPlanBeforeArchiveAccess) {
  PublisherFontTable table;
  uint8_t family = 0;
  ASSERT_EQ(table.internFamily("A", family), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 0, {}, "font.ttf", 400), PublisherFontTable::Result::Ok);
  publisherFontManifest::Plan invalid;
  invalid.families = 1; // Missing corresponding style bits.
  Storage.setFile(path, {});
  ZipFile zip(path);
  std::unique_ptr<publisherFontBatch::Batch> batch;
  EXPECT_EQ(publisherFontBatch::Batch::prepare(zip, table, invalid, batchGeneration, 0, {}, batch), publisherFontBatch::Status::Invalid);
  EXPECT_EQ(Storage.openCount, 0);
  EXPECT_EQ(batch, nullptr);
}

TEST_F(ZipFileTest, PublisherPinnedResolutionRequiresExactGenerationAndNeverReopensSource) {
  RestoreZipHeap restore;
  zipTestHeapFree = zipTestLargestBlock = 8 * 1024 * 1024;
  const std::string font("\0\1\0\0x", 5);
  Storage.setFile(path, batchArchive({{"a.ttf", font}}));
  PublisherFontTable table;
  uint8_t a = 0, missing = 0;
  ASSERT_EQ(table.internFamily("A", a), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.internFamily("Missing", missing), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(a, 0, {}, "a.ttf", 400), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(missing, 0, {}, "missing.ttf", 400), PublisherFontTable::Result::Ok);
  publisherFontManifest::Plan plan;
  ASSERT_TRUE(plan.add(a, 0));
  ASSERT_TRUE(plan.add(missing, 0));
  BatchTestOps ops;
  std::unique_ptr<publisherFontBatch::Batch> batch;
  ZipFile zip(path);
  ASSERT_EQ(publisherFontBatch::Batch::prepare(zip, table, plan, batchGeneration, 0, ops.operations(), batch),
            publisherFontBatch::Status::Ready);
  const auto opens = Storage.openCount;
  const auto hashes = ops.hashes;
  auto other = batchGeneration;
  other.back() = 1; // Even a generation sharing its first 15 bytes is a different owner.
  uint8_t face = 123;
  publisherFontManifest::Digest digest{};
  digest[0] = 77;
  EXPECT_EQ(batch->resolve(other, a, 0, face, digest), publisherFontManifest::ResolveResult::Unavailable);
  EXPECT_EQ(face, 123);
  EXPECT_EQ(digest[0], 77);
  EXPECT_EQ(batch->selectedBytes(other, a, 0).bytes, nullptr);
  EXPECT_EQ(batch->resolve(batchGeneration, a, 1, face, digest), publisherFontManifest::ResolveResult::Unavailable);
  EXPECT_EQ(face, 123);
  EXPECT_EQ(batch->resolve(batchGeneration, a, 0, face, digest), publisherFontManifest::ResolveResult::Available);
  EXPECT_EQ(face, 0);
  const auto view = batch->selectedBytes(batchGeneration, a, 0);
  static_assert(std::is_same_v<decltype(view.bytes), const uint8_t*>);
  ASSERT_NE(view.bytes, nullptr);
  EXPECT_EQ(view.size, font.size());
  EXPECT_EQ(std::memcmp(view.bytes, font.data(), font.size()), 0);
  EXPECT_EQ(batch->resolve(batchGeneration, missing, 0, face, digest), publisherFontManifest::ResolveResult::Available);
  EXPECT_EQ(face, publisherFontManifest::NO_FACE);
  struct ResolveContext {
    const publisherFontBatch::Batch* batch;
    publisherFontManifest::Generation generation;
  } context{batch.get(), batchGeneration};
  const auto resolve = [](void* raw, uint8_t family, uint8_t style, uint8_t& selected,
                          publisherFontManifest::Digest& hash) {
    auto& lookup = *static_cast<ResolveContext*>(raw);
    return lookup.batch->resolve(lookup.generation, family, style, selected, hash);
  };
  EXPECT_EQ(batch->manifest().verify(resolve, &context), publisherFontManifest::Result::Valid);
  publisherFontManifest::Collector changed;
  auto entry = batch->manifest()[0];
  entry.digest[0] ^= 1;
  ASSERT_TRUE(changed.record(entry));
  EXPECT_EQ(changed.verify(resolve, &context), publisherFontManifest::Result::Changed);
  context.generation = other;
  EXPECT_EQ(batch->manifest().verify(resolve, &context), publisherFontManifest::Result::Unavailable);
  EXPECT_EQ(Storage.openCount, opens);
  EXPECT_EQ(ops.hashes, hashes);
}

TEST_F(ZipFileTest, PublisherBatchRejectsZeroGenerationBeforeArchiveAccess) {
  PublisherFontTable table;
  uint8_t family = 0;
  ASSERT_EQ(table.internFamily("A", family), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 0, {}, "font.ttf", 400), PublisherFontTable::Result::Ok);
  Storage.setFile(path, {});
  ZipFile zip(path);
  BatchTestOps ops;
  std::unique_ptr<publisherFontBatch::Batch> batch;
  EXPECT_EQ(publisherFontBatch::Batch::prepare(zip, table, batchPlan(1, 1), {}, 0, ops.operations(), batch),
            publisherFontBatch::Status::Invalid);
  EXPECT_EQ(Storage.openCount, 0);
}

TEST_F(ZipFileTest, PublisherSharedSourceDoesNotAuthorizeUnplannedStyle) {
  RestoreZipHeap restore;
  zipTestHeapFree = zipTestLargestBlock = 8 * 1024 * 1024;
  const std::string font("\0\1\0\0x", 5);
  Storage.setFile(path, batchArchive({{"same.ttf", font}}));
  PublisherFontTable table;
  uint8_t family = 0;
  ASSERT_EQ(table.internFamily("A", family), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 0, {}, "same.ttf", 400), PublisherFontTable::Result::Ok);
  ASSERT_EQ(table.addFace(family, 1, {}, "same.ttf", 700), PublisherFontTable::Result::Ok);
  BatchTestOps ops;
  std::unique_ptr<publisherFontBatch::Batch> batch;
  ZipFile zip(path);
  ASSERT_EQ(publisherFontBatch::Batch::prepare(zip, table, batchPlan(1, 1), batchGeneration, 0, ops.operations(), batch),
            publisherFontBatch::Status::Ready);
  EXPECT_NE(batch->selectedBytes(batchGeneration, family, 0).bytes, nullptr);
  EXPECT_EQ(batch->selectedBytes(batchGeneration, family, 1).bytes, nullptr);
  EXPECT_EQ(ops.inspections, 1u);
}
