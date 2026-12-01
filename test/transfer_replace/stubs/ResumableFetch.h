#pragma once
#include <cstdint>
#include <functional>
#include <string>

namespace fake_http {
inline std::string body;
inline std::string authChallenge;
inline int status = 200;
inline bool restart = false;
}  // namespace fake_http
namespace freeink {
class SecureHttpClient {
 public:
  using Sink = std::function<bool(const uint8_t*, size_t)>;
  using Abort = std::function<bool()>;
  using AbortCallback = Abort;
  bool begin(const std::string&) { return true; }
  void setTimeout(int) {}
  void setInsecure() {}
  void setUserAgent(const char*) {}
  void setBasicAuth(const std::string&, const std::string&) {}
  void addHeader(const std::string&, const std::string&) {}
  static bool resolveUrl(const std::string&, const std::string& to, std::string& out) {
    out = to;
    return true;
  }
  int GET(const Sink& sink) { return sendRequest("GET", nullptr, 0, sink, {}); }
  int sendRequest(const char*, const uint8_t*, size_t, const Sink& sink, const Abort& abort = {}) {
    if (abort && abort()) {
      aborted_ = true;
      return fake_http::status;
    }
    status_ = fake_http::status;
    if (!fake_http::body.empty() &&
        !sink(reinterpret_cast<const uint8_t*>(fake_http::body.data()), fake_http::body.size()))
      complete_ = false;
    return status_;
  }
  int getStatus() const { return status_; }
  std::string getHeader(const char*) const { return {}; }
  std::string getCombinedHeader(const char*) const { return fake_http::authChallenge; }
  bool hasContentLength() const { return true; }
  size_t getContentLength() const { return fake_http::body.size(); }
  bool responseComplete() const { return complete_; }
  bool aborted() const { return aborted_; }

 private:
  int status_ = 0;
  bool complete_ = true, aborted_ = false;
};
struct FetchOptions {
  bool redirectToHttp = false;
};
struct FetchSink {
  std::function<bool(const uint8_t*, size_t)> write;
  std::function<bool()> rewind;
  std::function<void(size_t, size_t)> progress;
};
struct FetchResult {
  int status = 0;
  size_t bytes = 0, total = 0;
  bool aborted = false, stopped = false, complete = false;
};
inline std::string fetchOrigin(const std::string& url) { return url; }
inline FetchResult fetchResumable(const std::string&, const FetchOptions&,
                                  const std::function<void(SecureHttpClient&, bool)>& configure, const FetchSink& sink,
                                  const SecureHttpClient::AbortCallback& abort = {}) {
  SecureHttpClient client;
  if (configure) configure(client, true);
  FetchResult result;
  result.status = fake_http::status;
  if (abort && abort()) {
    result.aborted = true;
    return result;
  }
  if (result.status < 200 || result.status >= 300) return result;
  if (fake_http::restart) {
    const uint8_t wrong[] = {'b', 'a', 'd', '!'};
    if (!sink.write(wrong, sizeof(wrong)) || !sink.rewind()) {
      result.stopped = true;
      return result;
    }
  }
  const auto* bytes = reinterpret_cast<const uint8_t*>(fake_http::body.data());
  const size_t first = fake_http::body.size() < 2 ? fake_http::body.size() : 2;
  if ((first && !sink.write(bytes, first)) ||
      (fake_http::body.size() > first && !sink.write(bytes + first, fake_http::body.size() - first))) {
    result.stopped = true;
    return result;
  }
  result.bytes = result.total = fake_http::body.size();
  result.complete = true;
  return result;
}
}  // namespace freeink
