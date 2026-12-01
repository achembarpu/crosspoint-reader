#include "HttpDownloader.h"

#include <Arduino.h>
#include <Epub.h>
#include <Logging.h>
#include <Memory.h>
#include <ResumableFetch.h>

#include <algorithm>
#include <functional>
#include <string>

#include "EpubSignature.h"
#include "SafeDownloadFile.h"
#include "WifiPowerSaveGuard.h"

extern "C" void wolfSSL_Arduino_Serial_Print(const char* const msg) { LOG_DBG("WOLFSSL", "%s", msg); }

namespace {
// Per-socket-op timeout. Some OPDS download endpoints are slow to send headers
// (>15s) and chunked catalogs stall mid-body, so 15s killed them. 60s gives
// slow servers room.
constexpr int HTTP_TIMEOUT_MS = 60000;

constexpr int MAX_REDIRECTS = 5;

// postForm response cap: token responses are small JSON; a misbehaving server
// must not balloon the heap.
constexpr size_t MAX_RESPONSE_BYTES = 4096;

// Inspect the private stage without creating a cache or touching book progress.
bool validateStagedEpub(const char* path, void*) {
  auto book = makeUniqueNoThrow<Epub>(std::string(path), "/.crosspoint");
  if (!book) return false;
  Epub::SyncMetadata metadata;
  return book->loadSyncMetadata(metadata);
}

void applyCommonClientSetup(freeink::SecureHttpClient& http) {
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.setInsecure();
  // setUserAgent replaces SecureHttpClient's built-in UA; addHeader would
  // append a second User-Agent header, which strict servers reject (aiohttp
  // answers 400 "Duplicate 'User-Agent' header found").
  http.setUserAgent("CrossPoint-ESP32-" CROSSPOINT_VERSION);
}

// Written after every request, and read by the UI right after a failure.
int g_lastStatus = 0;
// Whether the last answer came from another origin than the request started at.
bool g_lastRedirected = false;
// Content-Disposition of the last successful GET response ("" when absent).
std::string g_lastContentDisposition;
uint32_t g_lastTransportMillis = 0;

// All HTTP(S) fetches go through wolfSSL (the firmware's only TLS stack: it
// speaks TLS 1.3 and reads large bodies reliably). Plain-http URLs still use a
// WiFiClient here, so this is safe for non-TLS targets too. A body cut short
// mid-transfer resumes with a Range request (see ResumableFetch.h).
HttpDownloader::DownloadError runGetSecure(const std::string& url, const std::string& username,
                                           const std::string& password,
                                           const std::vector<HttpDownloader::Header>& headers,
                                           const freeink::FetchSink& sink, const bool* cancelFlag = nullptr,
                                           size_t* bytesOut = nullptr, const bool downgradeRedirectsToHttp = false,
                                           freeink::SecureHttpClient** clientOut = nullptr) {
  WifiPowerSaveGuard psGuard;
  freeink::FetchOptions options;
  options.redirectToHttp = downgradeRedirectsToHttp;
  bool answeredBySameOrigin = true;
  const freeink::FetchResult result = freeink::fetchResumable(
      url, options,
      [&](freeink::SecureHttpClient& http, const bool sameOrigin) {
        if (clientOut) *clientOut = &http;
        answeredBySameOrigin = sameOrigin;
        applyCommonClientSetup(http);
        // Credentials and caller headers stay with the starting origin; a
        // redirect elsewhere (or to plain http) gets neither.
        if (sameOrigin) {
          if (!username.empty() && !password.empty()) http.setBasicAuth(username, password);
          for (const auto& h : headers) http.addHeader(h.first, h.second);
        }
        LOG_DBG("HTTP", "wolfSSL GET: %s (heap %u, max block %u)", url.c_str(), (unsigned)ESP.getFreeHeap(),
                (unsigned)ESP.getMaxAllocHeap());
      },
      sink, [cancelFlag] { return cancelFlag && *cancelFlag; });
  if (bytesOut) *bytesOut = result.bytes;
  // FetchResult::status is -1 when no response arrived (bad URL, DNS, connect, TLS).
  g_lastStatus = result.status < 0 ? 0 : result.status;
  g_lastRedirected = !answeredBySameOrigin;

  if (result.aborted) return HttpDownloader::ABORTED;
  if (result.stopped) return HttpDownloader::FILE_ERROR;
  if (result.status == 401 || result.status == 403) {
    LOG_ERR("HTTP", "wolfSSL request unauthorized: status %d: %s", result.status, url.c_str());
    return HttpDownloader::UNAUTHORIZED;
  }
  if (result.status < 200 || result.status >= 300) {
    LOG_ERR("HTTP", "wolfSSL request failed: status %d: %s", result.status, url.c_str());
    return HttpDownloader::HTTP_ERROR;
  }
  if (!result.complete) {
    LOG_ERR("HTTP", "wolfSSL incomplete: got %zu of %zu bytes", result.bytes, result.total);
    return HttpDownloader::HTTP_ERROR;
  }
  return HttpDownloader::OK;
}

}  // namespace

int HttpDownloader::lastStatus() { return g_lastStatus; }

bool HttpDownloader::lastAnswerRedirected() { return g_lastRedirected; }

const std::string& HttpDownloader::lastContentDisposition() { return g_lastContentDisposition; }

bool HttpDownloader::fetchUrl(const std::string& url, const DataCallback& onData, const std::string& username,
                              const std::string& password, const std::vector<Header>& headers) {
  LOG_DBG("HTTP", "Fetching: %s", url.c_str());
  freeink::FetchSink sink;
  sink.write = onData;
  return runGetSecure(url, username, password, headers, sink) == OK;
}

bool HttpDownloader::fetchUrl(const std::string& url, const DataCallback& onData, const FetchOptions& options) {
  // OPDS fetches need what fetchResumable withholds: the final HTTP status
  // and a 401 body (auth documents are served as 401 bodies). Direct GET with
  // a manual redirect loop; catalog feeds are small enough that Range resume
  // isn't worth carrying here (books go through downloadToFile, which has it).
  WifiPowerSaveGuard psGuard;
  std::string current = url;
  const std::string startOrigin = freeink::fetchOrigin(url);
  int status = 0;
  bool sinkStopped = false;
  if (options.wwwAuthenticateOut) options.wwwAuthenticateOut->clear();
  for (int hop = 0; hop <= MAX_REDIRECTS; ++hop) {
    freeink::SecureHttpClient http;
    if (!http.begin(current)) {
      LOG_ERR("HTTP", "bad URL: %s", current.c_str());
      status = 0;
      break;
    }
    applyCommonClientSetup(http);
    // Credentials belong to the starting origin only: a redirect to another
    // origin (a CDN) must not receive them.
    if (freeink::fetchOrigin(current) == startOrigin) {
      if (!options.bearer.empty()) {
        http.addHeader("Authorization", "Bearer " + options.bearer);
      } else if (!options.username.empty() && !options.password.empty()) {
        http.setBasicAuth(options.username, options.password);
      }
      for (const auto& h : options.headers) http.addHeader(h.first, h.second);
    }
    if (!options.accept.empty()) http.addHeader("Accept", options.accept);
    if (!options.acceptLanguage.empty()) http.addHeader("Accept-Language", options.acceptLanguage);

    LOG_DBG("HTTP", "wolfSSL GET: %s", current.c_str());
    status = http.GET([&](const uint8_t* data, size_t len) {
      const int st = http.getStatus();
      const bool wanted = (st >= 200 && st < 300) || (options.captureErrorBody && st == 401);
      if (!wanted) return true;  // redirect or error body: drain
      if (!onData(data, len)) {
        sinkStopped = true;
        return false;
      }
      return true;
    });
    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
      const std::string location = http.getHeader("location");
      if (location.empty() || !freeink::SecureHttpClient::resolveUrl(current, location, current)) break;
      continue;
    }
    if (status == 401 && options.wwwAuthenticateOut) {
#if defined(SIMULATOR)
      // The pinned simulator exposes one header value; the SDK combines repeated fields.
      *options.wwwAuthenticateOut = http.getHeader("www-authenticate");
#else
      *options.wwwAuthenticateOut = http.getCombinedHeader("www-authenticate");
#endif
    }
    break;
  }
  g_lastStatus = status > 0 ? status : 0;
  g_lastRedirected = freeink::fetchOrigin(current) != startOrigin;
  if (options.statusOut) *options.statusOut = g_lastStatus;
  return status >= 200 && status < 300 && !sinkStopped;
}

bool HttpDownloader::postForm(const std::string& url, const std::string& formBody, std::string& outResponse,
                              int* statusOut) {
  WifiPowerSaveGuard psGuard;
  outResponse.clear();
  freeink::SecureHttpClient http;
  if (!http.begin(url)) {
    LOG_ERR("HTTP", "bad URL: %s", url.c_str());
    if (statusOut) *statusOut = 0;
    return false;
  }
  applyCommonClientSetup(http);
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  LOG_DBG("HTTP", "wolfSSL POST: %s", url.c_str());
  const int status = http.sendRequest("POST", reinterpret_cast<const uint8_t*>(formBody.data()), formBody.size(),
                                      [&outResponse](const uint8_t* data, size_t len) {
                                        const size_t room =
                                            MAX_RESPONSE_BYTES - std::min(outResponse.size(), MAX_RESPONSE_BYTES);
                                        outResponse.append(reinterpret_cast<const char*>(data), std::min(len, room));
                                        return true;
                                      });
  if (statusOut) *statusOut = status > 0 ? status : 0;
  return status >= 200 && status < 300;
}

HttpDownloader::DownloadError HttpDownloader::postToFile(const std::string& url, const std::string& body,
                                                         const std::string& contentType, const std::string& destPath,
                                                         ProgressCallback progress, const bool* cancelFlag,
                                                         bool requireEpub, bool requireAbsent,
                                                         PrePublishCheck prePublish) {
  LOG_DBG("HTTP", "POST download: %s -> %s", url.c_str(), destPath.c_str());
  WifiPowerSaveGuard psGuard;

  if (requireAbsent && Storage.exists(destPath.c_str())) return DESTINATION_EXISTS;
  SafeDownloadFile output;
  if (!output.begin(destPath, requireAbsent, prePublish)) {
    LOG_ERR("HTTP", "Failed to open file for writing");
    return FILE_ERROR;
  }

  size_t downloaded = 0;
  bool writeFailed = false;
  EpubSignature signature;
  DownloadError result = OK;
  {
    freeink::SecureHttpClient http;
    if (!http.begin(url)) {
      LOG_ERR("HTTP", "bad URL: %s", url.c_str());
      return HTTP_ERROR;
    }
    applyCommonClientSetup(http);
    http.addHeader("Content-Type", contentType);
    const int status = http.sendRequest(
        "POST", reinterpret_cast<const uint8_t*>(body.data()), body.size(),
        [&](const uint8_t* data, size_t len) {
          const int st = http.getStatus();
          if (st < 200 || st >= 300) return true;  // drain the error body
          if (output.file().write(data, len) != len) {
            writeFailed = true;
            return false;
          }
          if (requireEpub) signature.add(data, len);
          downloaded += len;
          if (progress && http.hasContentLength()) progress(downloaded, http.getContentLength());
          return true;
        },
        [cancelFlag] { return cancelFlag && *cancelFlag; });
    if (http.aborted()) {
      result = ABORTED;
    } else if (writeFailed) {
      result = FILE_ERROR;
    } else if (status < 200 || status >= 300) {
      LOG_ERR("HTTP", "POST failed: status %d: %s", status, url.c_str());
      result = HTTP_ERROR;
    } else if (downloaded == 0) {
      LOG_ERR("HTTP", "no data received");
      result = HTTP_ERROR;
    } else if (http.hasContentLength() && downloaded != http.getContentLength()) {
      LOG_ERR("HTTP", "POST response incomplete: %zu of %zu bytes", downloaded, (size_t)http.getContentLength());
      result = HTTP_ERROR;
    } else if (!http.responseComplete()) {
      result = HTTP_ERROR;
    } else if (requireEpub && !signature.valid()) {
      result = INVALID_CONTENT;
    }
  }
  if (result != OK) return result;
  if (output.file().fileSize64() != downloaded) return FILE_ERROR;
  if (requireEpub && !output.validate(validateStagedEpub, nullptr)) return INVALID_CONTENT;
  if (!output.finish()) {
    LOG_ERR("HTTP", "Failed to move download into place: %s", destPath.c_str());
    return FILE_ERROR;
  }
  LOG_DBG("HTTP", "Downloaded %zu bytes", downloaded);
  return OK;
}

HttpDownloader::DownloadError HttpDownloader::downloadToFile(const std::string& url, const std::string& destPath,
                                                             ProgressCallback progress, const bool* cancelFlag,
                                                             const std::string& username, const std::string& password,
                                                             const std::vector<Header>& headers,
                                                             bool downgradeRedirectsToHttp, bool requireEpub,
                                                             StageValidator validator, void* validatorContext,
                                                             bool requireAbsent, PrePublishCheck prePublish) {
  LOG_DBG("HTTP", "Downloading: %s -> %s", url.c_str(), destPath.c_str());

  if (requireAbsent && Storage.exists(destPath.c_str())) return DESTINATION_EXISTS;
  SafeDownloadFile output;
  if (!output.begin(destPath, requireAbsent, prePublish)) {
    LOG_ERR("HTTP", "Failed to open file for writing");
    return FILE_ERROR;
  }

  // fetchResumable hides response headers, but the client it configures is
  // alive while its body reaches the sink, so read Content-Disposition there.
  g_lastContentDisposition.clear();
  freeink::SecureHttpClient* client = nullptr;
  EpubSignature signature;
  freeink::FetchSink sink;
  sink.write = [&](const uint8_t* data, size_t len) {
    if (client) {
      auto value = client->getCombinedHeader("content-disposition");
      if (!value.empty() || client->getStatus() != 206) g_lastContentDisposition = std::move(value);
      client = nullptr;
    }
    if (output.file().write(data, len) != len) return false;
    if (requireEpub) signature.add(data, len);
    return true;
  };
  sink.rewind = [&] {
    signature = {};
    return output.rewind();
  };
  sink.progress = progress;

  size_t downloaded = 0;
  const DownloadError result =
      runGetSecure(url, username, password, headers, sink, cancelFlag, &downloaded, downgradeRedirectsToHttp, &client);
  if (result != OK) return result;
  if (downloaded == 0) {
    LOG_ERR("HTTP", "no data received");
    return HTTP_ERROR;
  }
  if (requireEpub && !signature.valid()) return INVALID_CONTENT;
  if (output.file().fileSize64() != downloaded) return FILE_ERROR;
  if (requireEpub && !output.validate(validateStagedEpub, nullptr)) return INVALID_CONTENT;
  if (validator && !output.validate(validator, validatorContext)) return INVALID_CONTENT;
  if (!output.finish()) {
    LOG_ERR("HTTP", "Failed to move download into place: %s", destPath.c_str());
    return FILE_ERROR;
  }
  LOG_DBG("HTTP", "Downloaded %zu bytes", downloaded);
  return OK;
}
