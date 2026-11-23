"""Exercise production HTTP upload callbacks with the transaction helper and fake SD/NVS."""
from pathlib import Path
import os
import subprocess
import tempfile

repo = Path(__file__).resolve().parents[1]
dav = (repo / "src/network/WebDAVHandler.cpp").read_text()
web = (repo / "src/network/CrossPointWebServer.cpp").read_text()
events = (repo / "src/util/PluginEvents.cpp").read_text()

def method(source, signature):
    return signature + source.split(signature, 1)[1].split("\n}\n", 1)[0] + "\n}\n"

can_handle = method(dav, "bool WebDAVHandler::canHandle(WebServer& server, HTTPMethod method, const String& uri)")
can_raw = method(dav, "bool WebDAVHandler::canRaw(WebServer& server, const String& uri)")
dispatch = method(dav, "bool WebDAVHandler::handle(WebServer& server, HTTPMethod method, const String& uri)")
raw = method(dav, "void WebDAVHandler::raw(WebServer& server, const String& uri, HTTPRaw& raw)")
put = method(dav, "void WebDAVHandler::handlePut(WebServer& s)")
event_path = method(events, "bool safeEventDownloadPath(const std::string& path, const std::string& pluginDir)")
event_download = method(events, "int downloadEventAsset(const std::string& dest, const std::string& url, const std::string& method,\n                       const std::string& body, const pluginhttp::Headers& headers, const bool requireAbsent,\n                       const std::function<bool()>& shouldAbort)")
wsabort = method(web, "void CrossPointWebServer::abortWsUpload(const char* tag)")
wsevent = method(web, "void CrossPointWebServer::onWebSocketEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length)")
block = web.split("// Diagnostic counters for upload performance analysis", 1)[1].split(
    "\nvoid CrossPointWebServer::handleCreateFolder()", 1)[0]

harness = r'''
#include <cassert>
#include <cctype>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <HalStorage.h>
#include <Memory.h>
#include <nvs.h>
#include "ProtectedFileReplacement.h"
#include "ProtectedPaths.h"
#include "SafeDownloadFile.h"
#include "TransferAdmission.h"
#include "util/TaskWatchdog.h"
#define LOG_DBG(...) ((void)0)
void sleepImageChanged(const char*) {}
#define LOG_ERR(...) ((void)0)
struct String : std::string {
  using std::string::string;
  String() = default;
  String(const std::string& value) : std::string(value) {}
  String(size_t n) : std::string(std::to_string(n)) {}
  int lastIndexOf(char c) const { auto p = rfind(c); return p == npos ? -1 : static_cast<int>(p); }
  String substring(int a, int b) const { return substr(a, b-a); }
  String substring(int a) const { return substr(a); }
  int indexOf(char c, int from = 0) const { auto p = find(c, from); return p == npos ? -1 : static_cast<int>(p); }
  bool startsWith(const char* p) const { return rfind(p, 0) == 0; }
  long toInt() const { return std::stol(*this); }
  bool isEmpty() const { return empty(); }
  bool endsWith(const char* p) const { size_t n = strlen(p); return size() >= n && compare(size()-n,n,p)==0; }
};
String operator+(const char* a, const String& b) { return std::string(a) + static_cast<const std::string&>(b); }
bool invalidateOk = true;
bool invalidateBookDerivedCache(const std::string&) { return invalidateOk; }
bool isPathDefinitelyAbsent(const std::string& path) { return !fake::files.count(path); }
bool destinationHasReadingState = false;
bool bookStateDefinitelyAbsent(const std::string& path) {
  return !fake::files.count(path) && !destinationHasReadingState;
}
bool bookStateDefinitelyAbsentExceptBook(const std::string& path) {
  return fake::files.count(path) && !destinationHasReadingState;
}
unsigned long millis() { static unsigned long t = 0; return ++t; }
namespace FsHelpers {
bool isSafePathComponent(const String& s) { return !s.empty() && s.find('/') == s.npos; }
bool hasSuffix(std::string_view path, const char* suffix) {
  const size_t n = strlen(suffix);
  return path.size() >= n && !strncasecmp(path.data() + path.size() - n, suffix, n);
}
bool hasReflowableBookExtension(std::string_view path) {
  return hasSuffix(path, ".epub") || hasSuffix(path, ".txt") || hasSuffix(path, ".md");
}
bool hasXtcExtension(std::string_view path) { return hasSuffix(path, ".xtc") || hasSuffix(path, ".xtch"); }
}
namespace pluginhttp {
using Headers = std::vector<std::pair<std::string, std::string>>;
int fakeStatus = 200;
bool truncated = false, failWrite = false;
std::string payload = "new asset";
int requestStream(void*, const std::string&, const std::string&, const std::string&, const Headers&,
                  const std::function<bool(int, const Headers&, long)>& start,
                  const std::function<bool(const uint8_t*, size_t)>& data, bool& complete,
                  const std::function<bool()>&) {
  if (!start(fakeStatus, {}, static_cast<long>(payload.size()))) { complete = false; return -1; }
  if (failWrite) {
    for (const auto& entry : fake::files)
      if (entry.first.size() >= 4 && entry.first.compare(entry.first.size() - 4, 4, ".PRT") == 0)
        fake::failWritePath = entry.first;
    fake::writesUntilFailure = 0;
  }
  const bool consumed = data(reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
  complete = !truncated && consumed;
  return fakeStatus;
}
}
namespace library {
bool isLibraryBookFile(const char*) { return true; }
void markLibraryIndexDirty() {}
}
String normalizeWebPath(const String& s) { return s; }
constexpr int STR_MEMORY_ERROR = 1;
const char* tr(int) { return "memory error"; }
enum RawStatus { RAW_START, RAW_WRITE, RAW_END, RAW_ABORTED };
struct HTTPRaw { RawStatus status; const uint8_t* buf = nullptr; size_t currentSize = 0; size_t totalSize = 0; };
enum UploadStatus { UPLOAD_FILE_START, UPLOAD_FILE_WRITE, UPLOAD_FILE_END, UPLOAD_FILE_ABORTED };
struct HTTPUpload { UploadStatus status; String filename = "book.epub"; const uint8_t* buf = nullptr; size_t currentSize = 0; size_t totalSize = 0; };
struct Client { bool connected() const { return true; } };
enum HTTPMethod { HTTP_OPTIONS, HTTP_PROPFIND, HTTP_GET, HTTP_HEAD, HTTP_PUT, HTTP_DELETE, HTTP_MKCOL,
                  HTTP_MOVE, HTTP_COPY, HTTP_LOCK, HTTP_UNLOCK, HTTP_UNKNOWN };
int mutationCalls = 0;
struct WebServer {
  String path = "/books/book.epub";
  String overwrite = "1";
  HTTPUpload current{};
  int response = 0, sends = 0;
  HTTPMethod currentMethod = HTTP_GET;
  HTTPMethod method() const { return currentMethod; }
  String message;
  HTTPUpload& upload() { return current; }
  bool hasArg(const char* arg) { return std::string(arg) == "path"; }
  String arg(const char* arg) { return std::string(arg) == "path" ? "/books" : overwrite; }
  Client client() { return {}; }
  void send(int code, const char* = nullptr, const String& msg = "") { response = code; message = msg; ++sends; }
};
struct WebDAVHandler {
  String _putPath;
  bool _putOk = false, _putExisted = false, _putAdmission = false, _putTransaction = false, _putUnchanged = false;
  int _putErrorStatus = 500;
  ProtectedFileReplacement _replacement;
  String getRequestPath(WebServer& s) const { return s.path; }
  bool isProtectedPath(const String&) const { return false; }
  bool canHandle(WebServer&, HTTPMethod, const String&);
  bool canRaw(WebServer&, const String&);
  bool handle(WebServer&, HTTPMethod, const String&);
  void raw(WebServer&, const String&, HTTPRaw&);
  void handlePut(WebServer&);
  void handleOptions(WebServer&) {}
  void handlePropfind(WebServer&) {}
  void handleGet(WebServer&) {}
  void handleHead(WebServer&) {}
  void handleDelete(WebServer& server) { ++mutationCalls; Storage.remove(server.path.c_str()); server.send(204); }
  void handleMove(WebServer& server) { ++mutationCalls; Storage.remove(server.path.c_str()); server.send(204); }
  void handleMkcol(WebServer&) { ++mutationCalls; }
  void handleCopy(WebServer&) { ++mutationCalls; }
  void handleLock(WebServer&) {}
  void handleUnlock(WebServer&) {}
};
enum WStype_t { WStype_DISCONNECTED, WStype_CONNECTED, WStype_TEXT, WStype_BIN };
struct WebSocketsServer { String sent; void sendTXT(uint8_t, const String& message) { sent = message; } };
constexpr size_t WEBSOCKETS_SERVER_CLIENT_MAX = 4;
uint32_t wsLastActivity[WEBSOCKETS_SERVER_CLIENT_MAX]{};
ProtectedFileReplacement wsReplacement;
String wsUploadFileName, wsUploadPath, wsLastCompleteName;
size_t wsUploadSize = 0, wsUploadReceived = 0, wsLastProgressSent = 0, wsLastCompleteSize = 0;
unsigned long wsUploadStartTime = 0, wsLastCompleteAt = 0;
bool wsUploadInProgress = false;
uint8_t wsUploadClientNum = 255;
struct CrossPointWebServer {
  struct UploadState {
    String fileName, path = "/";
    size_t size = 0;
    bool success = false, stateConflict = false;
    String error = "";
    bool destinationExisted = false, admission = false, transaction = false;
    ProtectedFileReplacement replacement;
    static constexpr size_t UPLOAD_BUFFER_SIZE = 4096;
    std::unique_ptr<uint8_t[]> buffer;
    size_t bufferPos = 0;
  };
  bool running = true;
  WebServer* server;
  WebSocketsServer* wsServer = nullptr;
  bool dropUploadIfCancelled() const { return false; }
  void abortWsUpload(const char*);
  void onWebSocketEvent(uint8_t, WStype_t, uint8_t*, size_t);
  void handleUpload(UploadState&) const;
  void handleUploadPost(UploadState&) const;
};
''' + can_handle + can_raw + raw + dispatch + put + block + wsabort + wsevent + event_path + event_download + r'''
constexpr const char* DEST = "/books/book.epub";
constexpr const char* PROGRESS = "/.crosspoint/epub_42/progress.bin";
void reset() {
  fake::reset(); fake_nvs::reset(); transferadmission::clearAfterRecovery(); invalidateOk = true;
  pluginhttp::fakeStatus = 200; pluginhttp::truncated = pluginhttp::failWrite = false; pluginhttp::payload = "new asset";
  wsUploadInProgress = false; wsUploadClientNum = 255; mutationCalls = 0; destinationHasReadingState = false;
  fake::add("/books", "", true); fake::add(DEST, "old book"); fake::add(PROGRESS, "saved progress");
}
void checkOld() { assert(fake::files.at(DEST)->bytes == "old book"); assert(fake::files.at(PROGRESS)->bytes == "saved progress"); }
std::string stagePath() {
  for (const auto& entry : fake::files)
    if (entry.first.size() >= 4 && entry.first.compare(entry.first.size() - 4, 4, ".PRT") == 0) return entry.first;
  assert(false);
  return "";
}
void davFailedClose() {
  reset(); WebServer s; WebDAVHandler d; HTTPRaw start{RAW_START}, end{RAW_END};
  d.raw(s,"",start); fake::failClose.insert(stagePath());
  d.raw(s,"",end); d.handlePut(s);
  assert(s.response == 500 && !transferadmission::isBusy() && !transferadmission::needsRecovery());
  checkOld();
}
void multipartWrongLength() {
  reset(); WebServer s; CrossPointWebServer web{true, &s}; CrossPointWebServer::UploadState state;
  const uint8_t bytes[] = {'n','e','w'};
  s.current.status = UPLOAD_FILE_START; web.handleUpload(state);
  s.current.status = UPLOAD_FILE_WRITE; s.current.buf = bytes; s.current.currentSize = sizeof(bytes); web.handleUpload(state);
  s.current.status = UPLOAD_FILE_END; s.current.totalSize = sizeof(bytes) + 1; web.handleUpload(state); web.handleUploadPost(state);
  assert(s.response == 400 && !transferadmission::isBusy());
  checkOld();
}
void abortCloseFailure() {
  reset(); WebServer s; WebDAVHandler d; HTTPRaw start{RAW_START}, end{RAW_ABORTED};
  d.raw(s,"",start); fake::failClose.insert(stagePath());
  d.raw(s,"",end);
  // PREPARING never modifies the destination; recovery can clear the gate
  // after the failed close because SdFat closes the handle even on failure.
  assert(!transferadmission::isBusy() && !transferadmission::needsRecovery());
  checkOld();
}
void abortEraseFailure() {
  reset(); WebServer s; WebDAVHandler d; HTTPRaw start{RAW_START}, end{RAW_ABORTED};
  d.raw(s,"",start); fake_nvs::failCommit = true;
  d.raw(s,"",end);
  assert(transferadmission::needsRecovery());
  checkOld();
  fake_nvs::failCommit = false;
  assert(ProtectedFileReplacement::recover(invalidateBookDerivedCache, isPathDefinitelyAbsent) ==
         ProtectedFileReplacement::RecoveryResult::Recovered);
  checkOld();
}
void davUpload(bool newFile, bool invalidationFails, bool abort) {
  reset(); if (newFile) fake::files.erase(DEST);
  WebServer server; WebDAVHandler handler; const uint8_t bytes[] = {'n','e','w'};
  HTTPRaw start{RAW_START}, chunk{RAW_WRITE,bytes,sizeof(bytes),sizeof(bytes)}, end{abort ? RAW_ABORTED : RAW_END};
  handler.raw(server,"",start); assert(transferadmission::isBusy());
  handler.raw(server,"",chunk); invalidateOk = !invalidationFails;
  handler.raw(server,"",end); handler.handlePut(server);
  assert(fake::files.at(PROGRESS)->bytes == "saved progress");
  if (abort) { checkOld(); assert(!transferadmission::isBusy()); }
  else if (invalidationFails) { assert(server.response == 503 && transferadmission::needsRecovery()); checkOld(); }
  else { assert(server.response == (newFile ? 201 : 204)); assert(fake::files.at(DEST)->bytes == "new"); assert(!transferadmission::isBusy()); }
}
void multipart(bool newFile, bool invalidationFails, bool abort) {
  reset(); if (newFile) fake::files.erase(DEST);
  WebServer server; CrossPointWebServer web{true, &server}; CrossPointWebServer::UploadState state;
  const uint8_t bytes[] = {'n','e','w'};
  server.current.status = UPLOAD_FILE_START; web.handleUpload(state); assert(transferadmission::isBusy());
  server.current.status = UPLOAD_FILE_WRITE; server.current.buf = bytes; server.current.currentSize = sizeof(bytes); web.handleUpload(state);
  invalidateOk = !invalidationFails;
  server.current.totalSize = sizeof(bytes);
  server.current.status = abort ? UPLOAD_FILE_ABORTED : UPLOAD_FILE_END; web.handleUpload(state); web.handleUploadPost(state);
  assert(fake::files.at(PROGRESS)->bytes == "saved progress");
  if (abort) { checkOld(); assert(server.response == 400 && !transferadmission::isBusy()); }
  else if (invalidationFails) { checkOld(); assert(server.response == 400 && transferadmission::needsRecovery()); }
  else { assert(server.response == 200 && fake::files.at(DEST)->bytes == "new"); assert(!transferadmission::isBusy()); }
}
void blockedDavDispatch(HTTPMethod method) {
  WebServer s; s.currentMethod = method;
  WebDAVHandler handler;
  // The framework calls canHandle to select a handler before parsing the body.
  assert(handler.canHandle(s, method, s.path));
  assert(s.sends == 0);
  if (handler.canRaw(s, s.path)) {
    const uint8_t bytes[] = {'b', 'a', 'd'};
    HTTPRaw start{RAW_START}, chunk{RAW_WRITE, bytes, sizeof(bytes), sizeof(bytes)}, end{RAW_END};
    handler.raw(s, "", start); handler.raw(s, "", chunk); handler.raw(s, "", end);
  }
  // RequestHandler::process then dispatches to handle exactly once.
  assert(handler.handle(s, method, s.path));
  assert(s.sends == 1 && s.response == 503 && mutationCalls == 0);
}
void websocket(size_t size, bool fail, bool abort) {
  reset(); fake::files.erase(DEST);
  WebServer server; WebSocketsServer socket; CrossPointWebServer web{true, &server, &socket};
  std::string start = "START:book.epub:" + std::to_string(size) + ":/books";
  web.onWebSocketEvent(0, WStype_TEXT, reinterpret_cast<uint8_t*>(start.data()), start.size());
  if (size) {
    assert(socket.sent == "READY" && transferadmission::isBusy());
    blockedDavDispatch(HTTP_DELETE); blockedDavDispatch(HTTP_MOVE); blockedDavDispatch(HTTP_PUT);
    assert(fake::files.count(DEST) == 0 && transferadmission::isBusy());
    const uint8_t bytes[] = {'n','e','w'};
    if (abort) web.onWebSocketEvent(0, WStype_DISCONNECTED, nullptr, 0);
    else { invalidateOk = !fail; web.onWebSocketEvent(0, WStype_BIN, const_cast<uint8_t*>(bytes), sizeof(bytes)); }
  }
  assert(fake::files.at(PROGRESS)->bytes == "saved progress");
  if (abort) assert(!transferadmission::isBusy() && fake::files.count(DEST) == 0);
  else if (fail) assert(transferadmission::needsRecovery() && fake::files.count(DEST) == 0);
  else { assert(socket.sent == "DONE" && !transferadmission::isBusy()); assert(fake::files.at(DEST)->bytes == (size ? "new" : "")); }
}
void guardedUpload(bool identical) {
  const std::string data = identical ? "old book" : "new book";
  const auto* bytes = reinterpret_cast<const uint8_t*>(data.data());
  reset();
  destinationHasReadingState = true;
  WebServer server;
  WebDAVHandler handler;
  HTTPRaw start{RAW_START}, chunk{RAW_WRITE, bytes, data.size(), data.size()}, end{RAW_END};
  handler.raw(server, "", start); handler.raw(server, "", chunk);
  handler.raw(server, "", end); handler.handlePut(server);
  assert(server.response == (identical ? 204 : 409));
  assert(!transferadmission::isBusy() && !transferadmission::needsRecovery());
  checkOld();

  CrossPointWebServer web{true, &server};
  CrossPointWebServer::UploadState state;
  server.current.status = UPLOAD_FILE_START; web.handleUpload(state);
  server.current.status = UPLOAD_FILE_WRITE; server.current.buf = bytes;
  server.current.currentSize = data.size(); web.handleUpload(state);
  server.current.status = UPLOAD_FILE_END; server.current.totalSize = data.size();
  web.handleUpload(state); web.handleUploadPost(state);
  assert(server.response == (identical ? 200 : 409));
  assert(!transferadmission::isBusy() && !transferadmission::needsRecovery());
  checkOld();
}

void websocketRejectsOrphanedReadingState() {
  reset();
  fake::files.erase(DEST);
  destinationHasReadingState = true;
  WebServer server;
  WebSocketsServer socket;
  CrossPointWebServer web{true, &server, &socket};
  std::string start = "START:book.epub:3:/books";
  web.onWebSocketEvent(0, WStype_TEXT, reinterpret_cast<uint8_t*>(start.data()), start.size());
  assert(socket.sent == "READY");
  uint8_t bytes[] = {'n', 'e', 'w'};
  web.onWebSocketEvent(0, WStype_BIN, bytes, sizeof(bytes));
  assert(socket.sent.find("ERROR:Destination has saved reading state") == 0);
  assert(!transferadmission::isBusy() && !transferadmission::needsRecovery());
  assert(!fake::files.count(DEST) && fake::files.at(PROGRESS)->bytes == "saved progress");
}

void failedNewPublicationDoesNotBlockFurtherTransfers() {
  const uint8_t bytes[] = {'n','e','w'};
  reset(); fake::files.erase(DEST);
  WebServer server; WebDAVHandler handler;
  HTTPRaw start{RAW_START}, chunk{RAW_WRITE,bytes,sizeof(bytes),sizeof(bytes)}, end{RAW_END};
  handler.raw(server,"",start); handler.raw(server,"",chunk);
  fake::failWritePath = DEST; fake::writesUntilFailure = 0;
  handler.raw(server,"",end); handler.handlePut(server);
  assert(server.response == 500 && !transferadmission::isBusy() && !transferadmission::needsRecovery());
  assert(!fake::files.count(DEST) && fake::files.at(PROGRESS)->bytes == "saved progress");

  reset(); fake::files.erase(DEST);
  WebServer multipartServer; CrossPointWebServer multipartWeb{true, &multipartServer}; CrossPointWebServer::UploadState state;
  multipartServer.current.status = UPLOAD_FILE_START; multipartWeb.handleUpload(state);
  multipartServer.current.status = UPLOAD_FILE_WRITE; multipartServer.current.buf = bytes;
  multipartServer.current.currentSize = sizeof(bytes); multipartWeb.handleUpload(state);
  fake::failWritePath = DEST; fake::writesUntilFailure = 0;
  multipartServer.current.status = UPLOAD_FILE_END; multipartServer.current.totalSize = sizeof(bytes);
  multipartWeb.handleUpload(state); multipartWeb.handleUploadPost(state);
  assert(multipartServer.response == 400 && !transferadmission::isBusy() && !transferadmission::needsRecovery());
  assert(!fake::files.count(DEST) && fake::files.at(PROGRESS)->bytes == "saved progress");

  for (size_t size : {size_t{0}, size_t{3}}) {
    reset(); fake::files.erase(DEST);
    WebServer wsServer; WebSocketsServer socket; CrossPointWebServer web{true, &wsServer, &socket};
    std::string command = "START:book.epub:" + std::to_string(size) + ":/books";
    if (size == 0) fake::failClose.insert(DEST);
    web.onWebSocketEvent(0, WStype_TEXT, reinterpret_cast<uint8_t*>(command.data()), command.size());
    if (size) {
      assert(socket.sent == "READY");
      fake::failWritePath = DEST; fake::writesUntilFailure = 0;
      web.onWebSocketEvent(0, WStype_BIN, const_cast<uint8_t*>(bytes), sizeof(bytes));
    }
    assert(socket.sent.find("ERROR:") == 0 && !transferadmission::isBusy() && !transferadmission::needsRecovery());
    assert(!wsUploadInProgress && wsUploadClientNum == 255 && !fake::files.count(DEST));
    assert(fake::files.at(PROGRESS)->bytes == "saved progress");
  }
}
int main() {
  assert(safeEventDownloadPath("/sleep.bmp", "/.crosspoint/plugins/sample"));
  assert(safeEventDownloadPath("/.crosspoint/plugins/sample/image.bmp", "/.crosspoint/plugins/sample"));
  for (const char* path : {"/books/book.epub", "/books/book.XTCH", "/books/book.epub.key.tmp",
                           "/.crosspoint/epub_42/progress.bin", "/.crosspoint/bookmarks/a.json",
                           "/.crosspoint/plugins/other/image.bmp", "/.crosspoint//plugins/sample/image.bmp",
                           "/.crosspoint/plugins/sample/FOO~1.BMP"})
    assert(!safeEventDownloadPath(path, "/.crosspoint/plugins/sample"));
  for (int mode = 0; mode < 4; ++mode) {
    reset();
    fake::add("/sleep.bmp", "old asset"); fake::add("/sleep.bmp.part", "user part"); fake::add("/sleep.bmp.bak", "user backup");
    if (mode == 1) pluginhttp::fakeStatus = 401;
    if (mode == 2) pluginhttp::truncated = true;
    if (mode == 3) pluginhttp::failWrite = true;
    const int result = downloadEventAsset("/sleep.bmp", "url", "GET", "", {}, false, {});
    assert(result == (mode == 0 ? 200 : mode == 1 ? 401 : -1));
    assert(fake::files.at("/sleep.bmp")->bytes == (mode == 0 ? "new asset" : "old asset"));
    assert(fake::files.at("/sleep.bmp.part")->bytes == "user part");
    assert(fake::files.at("/sleep.bmp.bak")->bytes == "user backup");
    assert(!transferadmission::isBusy()); checkOld();
  }
  reset(); fake::add("/sleep.bmp", "user image");
  assert(downloadEventAsset("/sleep.bmp", "url", "GET", "", {}, true, {}) == -1);
  assert(fake::files.at("/sleep.bmp")->bytes == "user image");
  guardedUpload(true); guardedUpload(false); websocketRejectsOrphanedReadingState();
  failedNewPublicationDoesNotBlockFurtherTransfers();
  davFailedClose(); multipartWrongLength(); abortCloseFailure(); abortEraseFailure();
  websocket(3,false,false); websocket(0,false,false); websocket(3,true,false); websocket(3,false,true);
  davUpload(false,false,false); davUpload(true,false,false); davUpload(false,true,false); davUpload(false,false,true);
  multipart(false,false,false); multipart(true,false,false); multipart(false,true,false); multipart(false,false,true);
  reset(); transferadmission::setRecoveryRequired();
  blockedDavDispatch(HTTP_DELETE); blockedDavDispatch(HTTP_MOVE); blockedDavDispatch(HTTP_PUT);
  checkOld();
  WebServer s; WebDAVHandler d;
  assert(!d.canHandle(s, HTTP_UNKNOWN, s.path) && s.sends == 0);
}
'''

with tempfile.TemporaryDirectory(prefix="xpoint-transfer-callbacks-") as directory:
    source = Path(directory) / "callbacks.cpp"
    executable = Path(directory) / "callbacks"
    source.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-I", str(repo / "test/transfer_replace/stubs"),
                    "-I", str(repo / "src/network"), "-I", str(repo / "src"), "-I", str(repo / "lib/Memory"), str(source),
                    str(repo / "src/network/ProtectedFileReplacement.cpp"), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("HTTP callbacks preserve book state and gate failed transactions")
