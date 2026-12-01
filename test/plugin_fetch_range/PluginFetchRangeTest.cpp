#include <PluginFetchRange.h>
#include <ResumableFetch.h>
#include <gtest/gtest.h>

#include <string>
#include <string_view>

// The SDK host transport uses these stubs only for the unused HTTPS path.
namespace freeink {
SecureClient::~SecureClient() = default;
void SecureClient::setCACert(const char*) {}
void SecureClient::setInsecure() {}
int SecureClient::connect(IPAddress, uint16_t) { return 0; }
int SecureClient::connect(const char*, uint16_t) { return 0; }
size_t SecureClient::write(uint8_t) { return 0; }
size_t SecureClient::write(const uint8_t*, size_t) { return 0; }
int SecureClient::available() { return 0; }
int SecureClient::read() { return -1; }
int SecureClient::read(uint8_t*, size_t) { return -1; }
int SecureClient::peek() { return -1; }
void SecureClient::flush() {}
void SecureClient::stop() {}
uint8_t SecureClient::connected() { return 0; }
bool SecureClient::tls13Available() { return false; }
bool hostResolves(const char*) { return true; }
}  // namespace freeink

namespace {
struct Stage {
  std::string bytes = "0123";
  std::string destination = "user file";
  bool failRewind = false;
  bool rewind() {
    if (failRewind) return false;
    bytes.clear();
    return true;
  }
};

struct Request {
  explicit Request(size_t limit = 0, size_t offset = 4) : range(offset, limit), startOffset(offset) {
    if (!offset) stage.bytes.clear();
  }
  Stage stage;
  PluginFetchRange range;
  size_t startOffset;
  bool segmentAllowed = false;
  bool segmentBoundary = false;
  bool rangeUnsupported = false;
  bool rewindPending = false;
  bool interrupt = false;
  std::string expectedResource = "http://a/f";

  freeink::FetchResult run(std::initializer_list<const char*> replies) {
    FakeNet::replies().assign(replies.begin(), replies.end());
    FakeNet::requests().clear();
    FakeNet::hosts().clear();
    FakeNet::bytesRead() = 0;
    freeink::FetchOptions options;
    options.startOffset = startOffset;
    if (startOffset) options.validator = "\"v1\"";
    std::string currentValidator = options.validator;
    bool identityKnown = startOffset > 0;
    freeink::FetchSink sink;
    sink.response = [&](std::string_view url, std::string_view validator) {
      if (url != expectedResource || (identityKnown && !currentValidator.empty() && validator != currentValidator))
        return false;
      if (currentValidator.empty() && !validator.empty()) currentValidator.assign(validator);
      identityKnown = true;
      if (rewindPending) {
        if (!range.rewind(stage)) return false;
        rewindPending = false;
      }
      segmentAllowed = !validator.empty();
      return true;
    };
    sink.write = [&](const uint8_t* data, size_t size) {
      const size_t n = range.writeSize(size, segmentAllowed);
      stage.bytes.append(reinterpret_cast<const char*>(data), n);
      range.written += n;
      if (interrupt) return false;
      if (range.reachedBoundary(segmentAllowed)) {
        segmentBoundary = true;
        return false;
      }
      return true;
    };
    sink.rewind = [&] {
      if (!range.allowsRestart(!currentValidator.empty())) {
        rangeUnsupported = true;
        return false;
      }
      rewindPending = true;
      return true;
    };
    auto result = freeink::fetchResumable(
        "http://a/f", options,
        [](freeink::SecureHttpClient& http, bool sameOrigin) {
          if (sameOrigin) http.addHeader("Authorization", "Bearer secret");
        },
        sink);
    // Model the handler's completion gate; disk publication is covered by the simulator test.
    if (result.complete && stage.bytes.size() == range.written) stage.destination = stage.bytes;
    return result;
  }
};
}  // namespace

TEST(PluginFetchRange, BoundedIgnoredRangeKeepsStageAndStopsAfterOneChunk) {
  Request request(32);
  const std::string headers = "HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: 1048576\r\n\r\n";
  const std::string response = headers + std::string(1048576, 'x');
  const auto result = request.run({response.c_str()});
  EXPECT_FALSE(result.complete);
  EXPECT_TRUE(request.rangeUnsupported);
  EXPECT_EQ(request.stage.bytes, "0123");
  EXPECT_EQ(request.range.written, 4u);
  EXPECT_EQ(request.stage.destination, "user file");
  EXPECT_LE(FakeNet::bytesRead(), headers.size() + 2048);
  EXPECT_LT(FakeNet::bytesRead(), response.size());
}

TEST(PluginFetchRange, VerifiedPartialBytesBeforeIgnoredRetryRemainBounded) {
  Request request(32);
  const auto result = request.run(
      {"HTTP/1.1 206 Partial Content\r\nETag: \"v1\"\r\nContent-Range: bytes 4-9/10\r\nContent-Length: 6\r\n\r\n45",
       "HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: 10\r\n\r\n0123456789"});
  EXPECT_FALSE(result.complete);
  EXPECT_TRUE(request.rangeUnsupported);
  EXPECT_EQ(request.stage.bytes, "012345");
  EXPECT_EQ(request.range.written, 6u);
  EXPECT_EQ(request.stage.destination, "user file");
  ASSERT_EQ(FakeNet::requests().size(), 2u);
  EXPECT_NE(FakeNet::requests()[1].find("Range: bytes=6-"), std::string::npos);
}

TEST(PluginFetchRange, FirstBoundedRequestStopsOnIgnoredInternalRange) {
  Request request(32, 0);
  const auto result = request.run({"HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: 10\r\n\r\n01234",
                                   "HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: 10\r\n\r\n0123456789"});
  EXPECT_FALSE(result.complete);
  EXPECT_TRUE(request.rangeUnsupported);
  EXPECT_EQ(request.stage.bytes, "01234");
  EXPECT_EQ(request.range.written, 5u);
  EXPECT_EQ(request.stage.destination, "user file");
  ASSERT_EQ(FakeNet::requests().size(), 2u);
  EXPECT_NE(FakeNet::requests()[1].find("Range: bytes=5-"), std::string::npos);
  EXPECT_NE(FakeNet::requests()[1].find("If-Range: \"v1\""), std::string::npos);
}

TEST(PluginFetchRange, ExplicitUnboundedRetryRewritesOnlyForMatchingValidator) {
  Request request;
  const auto result = request.run({"HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: 10\r\n\r\n0123456789"});
  EXPECT_TRUE(result.complete);
  EXPECT_EQ(request.range.written, 10u);
  EXPECT_EQ(request.stage.destination, "0123456789");
  ASSERT_EQ(FakeNet::requests().size(), 1u);
  EXPECT_NE(FakeNet::requests()[0].find("Range: bytes=4-"), std::string::npos);
  EXPECT_NE(FakeNet::requests()[0].find("If-Range: \"v1\""), std::string::npos);
}

TEST(PluginFetchRange, ChangedValidatorForFullRestartKeepsStageAndDestination) {
  Request request;
  const auto result = request.run({"HTTP/1.1 200 OK\r\nETag: \"v2\"\r\nContent-Length: 10\r\n\r\nabcdefghij"});
  EXPECT_FALSE(result.complete);
  EXPECT_EQ(request.stage.bytes, "0123");
  EXPECT_EQ(request.stage.destination, "user file");
}

TEST(PluginFetchRange, ChangedValidatorForPartialContentNeverAppends) {
  Request request;
  const auto result =
      request.run({"HTTP/1.1 206 Partial Content\r\nETag: \"v2\"\r\nContent-Range: bytes 4-9/10\r\nContent-Length: "
                   "6\r\n\r\nXXXXXX"});
  EXPECT_FALSE(result.complete);
  EXPECT_EQ(request.stage.bytes, "0123");
  EXPECT_EQ(request.stage.destination, "user file");
}

TEST(PluginFetchRange, SameRedirectResourceCanRestart) {
  Request request;
  request.expectedResource = "http://a/target";
  const auto result = request.run({"HTTP/1.1 302 Found\r\nLocation: /target\r\nContent-Length: 0\r\n\r\n",
                                   "HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: 10\r\n\r\n0123456789"});
  EXPECT_TRUE(result.complete);
  EXPECT_EQ(request.stage.destination, "0123456789");
  ASSERT_EQ(FakeNet::requests().size(), 2u);
  EXPECT_NE(FakeNet::requests()[1].find("Authorization:"), std::string::npos);
}

TEST(PluginFetchRange, ChangedRedirectCannotPublishAFullRestart) {
  Request request;
  const auto result = request.run({"HTTP/1.1 302 Found\r\nLocation: http://b/f\r\nContent-Length: 0\r\n\r\n",
                                   "HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: 10\r\n\r\nXXXXXXXXXX"});
  EXPECT_FALSE(result.complete);
  EXPECT_EQ(request.stage.destination, "user file");
  EXPECT_EQ(request.stage.bytes, "0123");
  ASSERT_EQ(FakeNet::requests().size(), 2u);
  EXPECT_EQ(FakeNet::requests()[1].find("Authorization:"), std::string::npos);
}

TEST(PluginFetchRange, TruncatedRestartCanResumeWithMatchingValidator) {
  Request request;
  const auto result = request.run({"HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: 10\r\n\r\nabc",
                                   "HTTP/1.1 206 Partial Content\r\nETag: \"v1\"\r\nContent-Range: bytes "
                                   "3-9/10\r\nContent-Length: 7\r\n\r\ndefghij"});
  EXPECT_TRUE(result.complete);
  EXPECT_EQ(request.stage.destination, "abcdefghij");
  ASSERT_EQ(FakeNet::requests().size(), 2u);
  EXPECT_NE(FakeNet::requests()[1].find("Range: bytes=3-"), std::string::npos);
  EXPECT_NE(FakeNet::requests()[1].find("If-Range: \"v1\""), std::string::npos);
}

TEST(PluginFetchRange, TruncatedOrInterruptedRestartNeverPublishes) {
  {
    Request request;
    const auto result = request.run({"HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: 10\r\n\r\nabc"});
    EXPECT_FALSE(result.complete);
    EXPECT_EQ(request.stage.destination, "user file");
  }
  {
    Request request;
    request.interrupt = true;
    const auto result = request.run({"HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: 10\r\n\r\nabcdefghij"});
    EXPECT_FALSE(result.complete);
    EXPECT_EQ(request.stage.destination, "user file");
  }
  {
    Request request;
    request.stage.failRewind = true;
    const auto result = request.run({"HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: 10\r\n\r\nabcdefghij"});
    EXPECT_FALSE(result.complete);
    EXPECT_EQ(request.stage.bytes, "0123");
    EXPECT_EQ(request.stage.destination, "user file");
  }
}

TEST(PluginFetchRange, ValidPartialContentStillStopsAtRequestedBoundary) {
  Request request(3);
  const auto result =
      request.run({"HTTP/1.1 206 Partial Content\r\nETag: \"v1\"\r\nContent-Range: bytes 4-9/10\r\nContent-Length: "
                   "6\r\n\r\n456789"});
  EXPECT_FALSE(result.complete);
  EXPECT_TRUE(request.segmentBoundary);
  EXPECT_EQ(request.stage.bytes, "0123456");
  EXPECT_EQ(request.range.written, 7u);
  EXPECT_EQ(request.stage.destination, "user file");
}

TEST(PluginFetchRange, InterruptedUnvalidatedBodyCanRestartWithoutRange) {
  for (const char* tag : {"", "ETag: W/\"v1\"\r\n"}) {
    const std::string first = std::string("HTTP/1.1 200 OK\r\n") + tag + "Content-Length: 10\r\n\r\n01234";
    const std::string second = std::string("HTTP/1.1 200 OK\r\n") + tag + "Content-Length: 10\r\n\r\nabcdefghij";
    Request request(32, 0);
    const auto result = request.run({first.c_str(), second.c_str()});
    ASSERT_TRUE(result.complete);
    EXPECT_FALSE(request.rangeUnsupported);
    EXPECT_EQ(request.stage.destination, "abcdefghij");
    ASSERT_EQ(FakeNet::requests().size(), 2u);
    EXPECT_EQ(FakeNet::requests()[1].find("Range:"), std::string::npos);
  }
}

TEST(PluginFetchRange, UnvalidatedRetryCanBecomeBoundedWhenValidatorAppears) {
  Request request(3, 0);
  const auto result = request.run({"HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n01234",
                                   "HTTP/1.1 200 OK\r\nETag: \"v1\"\r\nContent-Length: 10\r\n\r\nabcdefghij"});
  EXPECT_FALSE(result.complete);
  EXPECT_TRUE(request.segmentBoundary);
  EXPECT_FALSE(request.rangeUnsupported);
  EXPECT_EQ(request.stage.bytes, "abc");
  EXPECT_EQ(request.stage.destination, "user file");
  ASSERT_EQ(FakeNet::requests().size(), 2u);
  EXPECT_EQ(FakeNet::requests()[1].find("Range:"), std::string::npos);
}

TEST(PluginFetchRange, UnvalidatedRetryRejectsChangedResourceBeforeRewind) {
  Request request(32, 0);
  const auto result = request.run({"HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n01234",
                                   "HTTP/1.1 302 Found\r\nLocation: http://b/f\r\nContent-Length: 0\r\n\r\n",
                                   "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabcdefghij"});
  EXPECT_FALSE(result.complete);
  EXPECT_EQ(request.stage.bytes, "01234");
  EXPECT_EQ(request.stage.destination, "user file");
  ASSERT_EQ(FakeNet::requests().size(), 3u);
}

TEST(PluginFetchRange, InitialBoundedRestartRequiresOptIn) {
  PluginFetchRange bounded(0, 3);
  EXPECT_FALSE(bounded.allowsRestart(true));
  EXPECT_TRUE(bounded.allowsRestart(false));
  PluginFetchRange resumed(4, 3);
  EXPECT_FALSE(resumed.allowsRestart(false));
  EXPECT_FALSE(resumed.allowsRestart(true));
  PluginFetchRange unbounded(0, 0);
  EXPECT_TRUE(unbounded.allowsRestart(true));
}
