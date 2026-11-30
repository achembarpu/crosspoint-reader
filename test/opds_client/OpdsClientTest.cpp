#include <Arduino.h>
#include <OpdsClient.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

ESPMock ESP;

namespace {
using namespace freeink::opds;

struct Response {
  int status;
  std::string body;
  std::string challenge;
};

class MockTransport : public OpdsTransport {
 public:
  std::vector<Response> responses;
  size_t index = 0;
  std::vector<HttpAuth> requests;

  HttpResult get(const std::string&, const HttpAuth& auth, const char*, const char*, bool captureErrorBody,
                 const OpdsDataSink& sink) override {
    requests.push_back(auth);
    const auto& response = responses.at(index++);
    bool accepted = true;
    if (!response.body.empty() &&
        ((response.status >= 200 && response.status < 300) || (captureErrorBody && response.status == 401))) {
      accepted = sink(reinterpret_cast<const uint8_t*>(response.body.data()), response.body.size());
    }
    return {response.status >= 200 && response.status < 300 && accepted, response.status, response.challenge};
  }
  bool postForm(const std::string&, const std::string&, std::string&, int&) override { return false; }
  std::string resolveUrl(const std::string&, const std::string& ref) override { return ref; }
};

TEST(OpdsClient, ForbiddenAfterBasicChallengeIsFetchFailure) {
  MockTransport transport;
  transport.responses = {{401, ""}, {401, R"({"error":"unauthorized"})", "Basic realm=\"catalog\""}, {403, ""}};
  OpdsClient client(transport);
  client.setServer("https://example.test/opds", "user", "password");
  OpdsFeedParser parser;
  EXPECT_EQ(client.fetchFeed("https://example.test/opds", parser), OpdsClient::FetchStatus::FetchFailed);
}

TEST(OpdsClient, NetworkFailureIsFetchFailure) {
  MockTransport transport;
  transport.responses = {{0, ""}};
  OpdsClient client(transport);
  OpdsFeedParser parser;
  EXPECT_EQ(client.fetchFeed("https://example.test/opds", parser), OpdsClient::FetchStatus::FetchFailed);
}

TEST(OpdsClient, MalformedSuccessfulFeedIsParseFailure) {
  MockTransport transport;
  transport.responses = {{200, "<feed>"}};
  OpdsClient client(transport);
  OpdsFeedParser parser;
  EXPECT_EQ(client.fetchFeed("https://example.test/opds", parser), OpdsClient::FetchStatus::ParseFailed);
}

TEST(OpdsClient, RejectedMalformedChunkIsParseFailure) {
  MockTransport transport;
  transport.responses = {{200, "<feed><entry></feed>"}};
  OpdsClient client(transport);
  OpdsFeedParser parser;
  EXPECT_EQ(client.fetchFeed("https://example.test/opds", parser), OpdsClient::FetchStatus::ParseFailed);
}

TEST(OpdsClient, BasicChallengeCanLoadAtomFeed) {
  MockTransport transport;
  transport.responses = {{401, ""},
                         {401, R"({"error":"unauthorized"})", "Basic realm=\"catalog\""},
                         {200, "<feed xmlns=\"http://www.w3.org/2005/Atom\"><title>Catalog</title></feed>"}};
  OpdsClient client(transport);
  client.setServer("https://example.test/opds", "user", "password");
  OpdsFeedParser parser;
  EXPECT_EQ(client.fetchFeed("https://example.test/opds", parser), OpdsClient::FetchStatus::Ok);
  EXPECT_EQ(parser.getFeedTitle(), "Catalog");
  ASSERT_EQ(transport.requests.size(), 3);
  EXPECT_EQ(transport.requests[0].username, "user");
  EXPECT_TRUE(transport.requests[1].username.empty());
  EXPECT_EQ(transport.requests[2].username, "user");
  EXPECT_EQ(transport.requests[2].password, "password");
}
}  // namespace
