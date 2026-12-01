#include "WebDAVHandler.h"

#include <FsHelpers.h>
#include <HalStorage.h>
#include <HiddenItems.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <Memory.h>
#include <strings.h>

#include <algorithm>
#include <functional>

#include "BookMoveJournal.h"
#include "ClippingStore.h"
#include "CrossPointState.h"
#include "ProtectedPaths.h"
#include "RecentBooksStore.h"
#include "TransferAdmission.h"
#include "util/BookCacheUtils.h"
#include "util/BookmarkUtil.h"
#include "util/StoragePathUtils.h"
#include "util/TaskWatchdog.h"

namespace {
// RFC 1123 date format helper: "Sun, 06 Nov 1994 08:49:37 GMT"
// ESP32 doesn't have real-time clock set by default, so we use a fixed epoch date
// as a fallback. The date is not critical for WebDAV Class 1 operations.
const char* FIXED_DATE = "Thu, 01 Jan 2024 00:00:00 GMT";
}  // namespace

// ── RequestHandler interface ─────────────────────────────────────────────────

bool WebDAVHandler::canHandle(WebServer& server, HTTPMethod method, const String& uri) {
  (void)server;
  (void)uri;
  switch (method) {
    case HTTP_OPTIONS:
    case HTTP_PROPFIND:
    case HTTP_GET:
    case HTTP_HEAD:
    case HTTP_PUT:
    case HTTP_DELETE:
    case HTTP_MKCOL:
    case HTTP_MOVE:
    case HTTP_COPY:
    case HTTP_LOCK:
    case HTTP_UNLOCK:
      return true;
    default:
      return false;
  }
}

bool WebDAVHandler::canRaw(WebServer& server, const String& uri) {
  (void)uri;
  return server.method() == HTTP_PUT;
}

void WebDAVHandler::raw(WebServer& server, const String& uri, HTTPRaw& raw) {
  (void)uri;
  const auto endAdmission = [this]() {
    if (_putAdmission) transferadmission::end();
    _putAdmission = false;
  };
  const auto cancelReplacement = [this, &endAdmission]() {
    _replacement.abort();
    const auto recovered = ProtectedFileReplacement::recover(invalidateBookDerivedCache, isPathDefinitelyAbsent);
    if (recovered == ProtectedFileReplacement::RecoveryResult::RecoveryRequired) {
      transferadmission::setRecoveryRequired();
      _putAdmission = false;
      _putErrorStatus = 503;
    } else {
      endAdmission();
    }
    _putTransaction = false;
  };
  if (raw.status == RAW_START) {
    _putOk = false;
    _putExisted = false;
    _putAdmission = false;
    _putTransaction = false;
    _putUnchanged = false;
    _putErrorStatus = 500;
    _putPath = getRequestPath(server);
    if (isProtectedPath(_putPath)) return;
    if (!transferadmission::tryBegin(false)) {
      _putErrorStatus = 503;
      return;
    }
    _putAdmission = true;
    const int lastSlash = _putPath.lastIndexOf('/');
    if (lastSlash > 0) {
      const String parent = _putPath.substring(0, lastSlash);
      if (!parent.isEmpty() && !Storage.exists(parent.c_str())) {
        endAdmission();
        return;
      }
    }
    HalFile existing = Storage.open(_putPath.c_str());
    if (existing) {
      if (existing.isDirectory() || !existing.close()) {
        endAdmission();
        return;
      }
      _putExisted = true;
    } else if (!isPathDefinitelyAbsent(_putPath.c_str())) {
      endAdmission();
      return;
    }
    const auto result = _replacement.begin(_putPath.c_str(), _putExisted, isPathDefinitelyAbsent);
    if (result != ProtectedFileReplacement::BeginResult::Ready) {
      if (result == ProtectedFileReplacement::BeginResult::RecoveryRequired) {
        transferadmission::setRecoveryRequired();
        _putAdmission = false;
        _putErrorStatus = 503;
      } else {
        endAdmission();
      }
      return;
    }
    _putTransaction = true;
    _putOk = true;
  } else if (raw.status == RAW_WRITE) {
    if (!_putOk || !_putTransaction) return;
    HalFile& file = _replacement.stagedFile();
    resetTaskWatchdogIfSubscribed();
    if (!file || file.write(raw.buf, raw.currentSize) != raw.currentSize) _putOk = false;
  } else if (raw.status == RAW_END) {
    if (!_putTransaction) {
      endAdmission();
    } else if (!_putOk) {
      cancelReplacement();
    } else {
      const auto result = _replacement.finishWebTransfer(invalidateBookDerivedCache, isPathDefinitelyAbsent);
      _putTransaction = false;
      using Result = ProtectedFileReplacement::Result;
      _putUnchanged = result == Result::Unchanged;
      _putOk = result == Result::Installed || _putUnchanged;
      if (result == Result::StateConflict) _putErrorStatus = 409;
      if (result == Result::RecoveryRequired || result == Result::InstalledCleanupPending) {
        transferadmission::setRecoveryRequired();
        _putAdmission = false;
        _putErrorStatus = 503;
      } else {
        endAdmission();
      }
    }
  } else if (raw.status == RAW_ABORTED) {
    _putOk = false;
    if (_putTransaction)
      cancelReplacement();
    else
      endAdmission();
  }
}

bool WebDAVHandler::handle(WebServer& server, HTTPMethod method, const String& uri) {
  (void)uri;
  if (transferadmission::needsRecovery() || transferadmission::isBusy()) {
    server.send(503, "text/plain", "Transfer recovery required or upload in progress");
    return true;
  }
  switch (method) {
    case HTTP_OPTIONS:
      handleOptions(server);
      return true;
    case HTTP_PROPFIND:
      handlePropfind(server);
      return true;
    case HTTP_GET:
      handleGet(server);
      return true;
    case HTTP_HEAD:
      handleHead(server);
      return true;
    case HTTP_PUT:
      handlePut(server);
      return true;
    case HTTP_DELETE:
      handleDelete(server);
      return true;
    case HTTP_MKCOL:
      handleMkcol(server);
      return true;
    case HTTP_MOVE:
      handleMove(server);
      return true;
    case HTTP_COPY:
      handleCopy(server);
      return true;
    case HTTP_LOCK:
      handleLock(server);
      return true;
    case HTTP_UNLOCK:
      handleUnlock(server);
      return true;
    default:
      return false;
  }
}

// ── OPTIONS ──────────────────────────────────────────────────────────────────

void WebDAVHandler::handleOptions(WebServer& s) {
  s.sendHeader("DAV", "1");
  s.sendHeader("Allow",
               "OPTIONS, GET, HEAD, PUT, DELETE, "
               "PROPFIND, MKCOL, MOVE, COPY, LOCK, UNLOCK");
  s.sendHeader("MS-Author-Via", "DAV");
  s.send(200);
  LOG_DBG("DAV", "OPTIONS %s", s.uri().c_str());
}

// ── PROPFIND ─────────────────────────────────────────────────────────────────

void WebDAVHandler::handlePropfind(WebServer& s) {
  String path = getRequestPath(s);
  int depth = getDepth(s);

  LOG_DBG("DAV", "PROPFIND %s depth=%d", path.c_str(), depth);

  if (isProtectedPath(path)) {
    s.send(403, "text/plain", "Forbidden");
    return;
  }

  // Check if path exists
  if (!Storage.exists(path.c_str()) && path != "/") {
    s.send(404, "text/plain", "Not Found");
    return;
  }

  HalFile root = Storage.open(path.c_str());
  if (!root) {
    if (path == "/") {
      // Root should always work — send minimal response
      s.setContentLength(CONTENT_LENGTH_UNKNOWN);
      s.send(207, "application/xml; charset=\"utf-8\"", "");
      s.sendContent(
          "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
          "<D:multistatus xmlns:D=\"DAV:\">\n");
      sendPropEntry(s, "/", true, 0, FIXED_DATE);
      s.sendContent("</D:multistatus>\n");
      s.sendContent("");
      return;
    }
    s.send(500, "text/plain", "Failed to open");
    return;
  }

  bool isDir = root.isDirectory();

  s.setContentLength(CONTENT_LENGTH_UNKNOWN);
  s.send(207, "application/xml; charset=\"utf-8\"", "");
  s.sendContent(
      "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
      "<D:multistatus xmlns:D=\"DAV:\">\n");

  // Entry for the resource itself
  if (isDir) {
    sendPropEntry(s, path, true, 0, FIXED_DATE);
  } else {
    sendPropEntry(s, path, false, root.size(), FIXED_DATE);
    root.close();
    s.sendContent("</D:multistatus>\n");
    s.sendContent("");
    return;
  }

  // If depth > 0 and it's a directory, list children
  if (depth > 0) {
    HalFile file = root.openNextFile();
    char name[500];
    while (file) {
      file.getName(name, sizeof(name));
      String fileName(name);

      // Skip hidden/protected items
      bool shouldHide = fileName.startsWith(".");
      if (!shouldHide) {
        for (const auto* item : FsHelpers::HIDDEN_ITEMS) {
          if (fileName.equals(item)) {
            shouldHide = true;
            break;
          }
        }
      }

      if (!shouldHide) {
        String childPath = path;
        if (!childPath.endsWith("/")) childPath += "/";
        childPath += fileName;

        if (file.isDirectory()) {
          sendPropEntry(s, childPath, true, 0, FIXED_DATE);
        } else {
          sendPropEntry(s, childPath, false, file.size(), FIXED_DATE);
        }
      }

      file.close();
      yield();
      resetTaskWatchdogIfSubscribed();
      file = root.openNextFile();
    }
  }

  root.close();
  s.sendContent("</D:multistatus>\n");
  s.sendContent("");
}

void WebDAVHandler::sendPropEntry(WebServer& s, const String& path, bool isDir, size_t size,
                                  const String& lastModified) const {
  String href;
  urlEncodePath(path, href);
  // Ensure directory hrefs end with /
  if (isDir && !href.endsWith("/")) href += "/";

  String xml = "<D:response><D:href>";
  xml += href;
  xml += "</D:href><D:propstat><D:prop>";

  if (isDir) {
    xml += "<D:resourcetype><D:collection/></D:resourcetype>";
  } else {
    xml += "<D:resourcetype/>";
    xml += "<D:getcontentlength>";
    xml += String(size);
    xml += "</D:getcontentlength>";
    String mime = getMimeType(path);
    xml += "<D:getcontenttype>";
    xml += mime;
    xml += "</D:getcontenttype>";
  }

  xml += "<D:getlastmodified>";
  xml += lastModified;
  xml += "</D:getlastmodified>";

  xml += "</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>\n";

  s.sendContent(xml);
}

// ── GET ──────────────────────────────────────────────────────────────────────

void WebDAVHandler::handleGet(WebServer& s) {
  String path = getRequestPath(s);
  LOG_DBG("DAV", "GET %s", path.c_str());

  if (isProtectedPath(path)) {
    s.send(403, "text/plain", "Forbidden");
    return;
  }

  if (!Storage.exists(path.c_str())) {
    s.send(404, "text/plain", "Not Found");
    return;
  }

  HalFile file = Storage.open(path.c_str());
  if (!file) {
    s.send(500, "text/plain", "Failed to open file");
    return;
  }
  if (file.isDirectory()) {
    file.close();
    // For directories, return a PROPFIND-like response or redirect
    s.send(405, "text/plain", "Method Not Allowed");
    return;
  }

  String contentType = getMimeType(path);
  const size_t fileSize = file.size();
  file.close();

  s.setContentLength(fileSize);
  s.send(200, contentType.c_str(), "");

  // **This used to be `client.write(file)`, and it sent exactly one byte.**
  //
  // It worked while `Storage.open()` returned an SdFat `FsFile`, which derives
  // from `Stream`: the call matched `NetworkClient::write(Stream&)` and streamed
  // the file. `HalFile` derives from `Print`, not `Stream` (lib/hal/HalStorage.h),
  // so that overload stopped matching, the compiler took `HalFile::operator bool()`
  // instead, promoted the `true` to `uint8_t`, and wrote a single `0x01`. **The
  // call site never changed; its meaning did**, and nothing warned because every
  // step is a legal conversion.
  //
  // The reply still carried the real Content-Length, so a client waited for a
  // body that never arrived and reported a truncated transfer rather than an
  // error, which is why this reads as a flaky network rather than a server bug.
  NetworkClient client = s.client();
  if (!Storage.readFileToStream(path.c_str(), client)) {
    LOG_ERR("DAV", "GET %s: failed to stream file", path.c_str());
  }
}

// ── HEAD ─────────────────────────────────────────────────────────────────────

void WebDAVHandler::handleHead(WebServer& s) {
  String path = getRequestPath(s);
  LOG_DBG("DAV", "HEAD %s", path.c_str());

  if (isProtectedPath(path)) {
    s.send(403, "text/plain", "");
    return;
  }

  if (!Storage.exists(path.c_str())) {
    s.send(404, "text/plain", "");
    return;
  }

  HalFile file = Storage.open(path.c_str());
  if (!file) {
    s.send(500, "text/plain", "");
    return;
  }

  if (file.isDirectory()) {
    file.close();
    s.send(200, "text/html", "");
    return;
  }

  String contentType = getMimeType(path);
  s.setContentLength(file.size());
  s.send(200, contentType.c_str(), "");
  file.close();
}

// ── PUT ──────────────────────────────────────────────────────────────────────

void WebDAVHandler::handlePut(WebServer& s) {
  // Body was already received via canRaw/raw callbacks
  String path = getRequestPath(s);
  LOG_DBG("DAV", "PUT %s", path.c_str());

  if (isProtectedPath(path)) {
    s.send(403, "text/plain", "Forbidden");
    return;
  }

  if (!_putOk) {
    s.send(_putErrorStatus, "text/plain",
           _putErrorStatus == 409 ? "Destination has saved reading state or could not be checked"
                                  : "Write failed or recovery required");
    return;
  }

  if (!_putUnchanged) sleepImageChanged(path.c_str());
  if (!_putUnchanged && library::isLibraryBookFile(path.c_str())) library::markLibraryIndexDirty();
  s.send(_putExisted ? 204 : 201);
  LOG_DBG("DAV", "PUT complete: %s", path.c_str());
}

// ── DELETE ───────────────────────────────────────────────────────────────────

void WebDAVHandler::handleDelete(WebServer& s) {
  String path = getRequestPath(s);
  LOG_DBG("DAV", "DELETE %s", path.c_str());

  if (path == "/" || path.isEmpty()) {
    s.send(403, "text/plain", "Cannot delete root");
    return;
  }

  if (isProtectedPath(path)) {
    s.send(403, "text/plain", "Forbidden");
    return;
  }

  if (!Storage.exists(path.c_str())) {
    s.send(404, "text/plain", "Not Found");
    return;
  }

  HalFile file = Storage.open(path.c_str());
  if (!file) {
    s.send(500, "text/plain", "Failed to open");
    return;
  }

  if (file.isDirectory()) {
    // Check if directory is empty
    HalFile entry = file.openNextFile();
    if (entry) {
      entry.close();
      file.close();
      s.send(409, "text/plain", "Directory not empty");
      return;
    }
    file.close();
    if (Storage.rmdir(path.c_str())) {
      s.send(204);
    } else {
      s.send(500, "text/plain", "Failed to remove directory");
    }
  } else {
    file.close();
    if (removeBookFile(path.c_str())) {
      s.send(204);
    } else {
      s.send(500, "text/plain", "Failed to delete file");
    }
  }
}

// ── MKCOL ────────────────────────────────────────────────────────────────────

void WebDAVHandler::handleMkcol(WebServer& s) {
  String path = getRequestPath(s);
  LOG_DBG("DAV", "MKCOL %s", path.c_str());

  if (isProtectedPath(path)) {
    s.send(403, "text/plain", "Forbidden");
    return;
  }

  // MKCOL must not have a body (RFC 4918)
  if (s.clientContentLength() > 0) {
    s.send(415, "text/plain", "Unsupported Media Type");
    return;
  }

  if (Storage.exists(path.c_str())) {
    s.send(405, "text/plain", "Already exists");
    return;
  }

  // Check parent exists
  int lastSlash = path.lastIndexOf('/');
  if (lastSlash > 0) {
    String parentPath = path.substring(0, lastSlash);
    if (!parentPath.isEmpty() && !Storage.exists(parentPath.c_str())) {
      s.send(409, "text/plain", "Parent directory does not exist");
      return;
    }
  }

  if (Storage.mkdir(path.c_str())) {
    s.send(201);
    LOG_DBG("DAV", "Created directory: %s", path.c_str());
  } else {
    s.send(500, "text/plain", "Failed to create directory");
  }
}

// MOVE of reader state needs a separate transaction. Do not detach existing
// progress, clipping records, or book protection sidecars from their source.
namespace {
bool pathOrParentDefinitelyAbsent(std::string path) {
  if (path.empty() || path.front() != '/') return false;
  while (path.size() > 1) {
    if (isPathDefinitelyAbsent(path)) return true;
    const auto slash = path.find_last_of('/');
    if (slash == std::string::npos || slash == 0) return false;
    path.resize(slash);
  }
  return false;
}

bool referencedByReadingState(const std::string& path, HalFile& source) {
  const auto referencesSource = [&](const std::string& savedPath) {
    if (savedPath.empty()) return false;
    if (savedPath == path) return true;
    HalFile saved = Storage.open(savedPath.c_str());
    if (!saved) return !pathOrParentDefinitelyAbsent(savedPath);
    if (saved.isDirectory()) return !saved.close();
    const bool sourceEmpty = source.fileSize64() == 0;
    const bool savedEmpty = saved.fileSize64() == 0;
    const auto sourceCluster = source.firstCluster();
    const auto savedCluster = saved.firstCluster();
    if (!saved.close()) return true;
    if (sourceEmpty && savedEmpty) return true;
    if (sourceEmpty != savedEmpty) {
      const auto nonemptyCluster = sourceEmpty ? savedCluster : sourceCluster;
      const auto emptyCluster = sourceEmpty ? sourceCluster : savedCluster;
      return nonemptyCluster < 2 || (emptyCluster >= 2 && emptyCluster == nonemptyCluster);
    }
    return sourceCluster < 2 || savedCluster < 2 || sourceCluster == savedCluster;
  };
  if (referencesSource(APP_STATE.openEpubPath)) return true;
  for (const auto& recent : RECENT_BOOKS.getBooks()) {
    if (referencesSource(recent.path)) return true;
  }
  return false;
}

bool sourceWithoutState(const std::string& path) {
  if (protectedpaths::isBookProtectionSidecar(path.c_str())) return false;
  for (const char* suffix : {".key", ".rights", ".key.tmp", ".rights.tmp"})
    if (!isPathDefinitelyAbsent(path + suffix)) return false;
  if (isPathDefinitelyAbsent("/.crosspoint")) return true;
  HalFile root = Storage.open("/.crosspoint");
  if (!root || !root.isDirectory() || !root.close()) return false;
  const std::string hash = std::to_string(std::hash<std::string>{}(path));
  for (const char* prefix : {"epub_", "txt_", "xtc_"}) {
    if (!isPathDefinitelyAbsent(std::string("/.crosspoint/") + prefix + hash)) return false;
  }
  const std::string bookmarksDir = "/.crosspoint/bookmarks";
  if (!isPathDefinitelyAbsent(bookmarksDir)) {
    HalFile bookmarks = Storage.open(bookmarksDir.c_str());
    if (!bookmarks || !bookmarks.isDirectory() || !bookmarks.close()) return false;
    const std::string bookmark = BookmarkUtil::getBookmarkPath(path);
    for (const char* suffix : {"", ".tmp", ".bak", ".owner", ".0", ".1"}) {
      if (!isPathDefinitelyAbsent(bookmark + suffix)) return false;
    }
  }
  const auto ownedBookmarksDir = BookmarkUtil::getOwnedBookmarksDir();
  if (!isPathDefinitelyAbsent(ownedBookmarksDir)) {
    HalFile bookmarks = Storage.open(ownedBookmarksDir.c_str());
    if (!bookmarks || !bookmarks.isDirectory() || !bookmarks.close()) return false;
    const auto bookmark = BookmarkUtil::getOwnedBookmarkPath(path);
    for (const char* suffix : {"", ".tmp", ".bak", ".owner", ".0", ".1"})
      if (!isPathDefinitelyAbsent(bookmark + suffix)) return false;
  }
  const std::string directory = "/.crosspoint/clippings";
  if (isPathDefinitelyAbsent(directory)) return true;
  HalFile parent = Storage.open(directory.c_str());
  if (!parent || !parent.isDirectory() || !parent.close()) return false;
  const std::string clipping = directory + "/epub_" + hash + ".bin";
  for (const char* suffix : {"", ".bak", ".tmp", ".deleted", ".migrate.bak"}) {
    if (!isPathDefinitelyAbsent(clipping + suffix)) return false;
  }
  return true;
}
}  // namespace

void WebDAVHandler::handleMove(WebServer& s) { copyOrMove(s, true); }
void WebDAVHandler::handleCopy(WebServer& s) { copyOrMove(s, false); }

void WebDAVHandler::copyOrMove(WebServer& s, bool move) {
  const String srcPath = getRequestPath(s);
  const String dstPath = getDestinationPath(s);
  if (srcPath == "/" || srcPath.isEmpty() || isProtectedPath(srcPath) || isProtectedPath(dstPath)) {
    s.send(403, "text/plain", "Forbidden");
    return;
  }
  if (dstPath.isEmpty()) {
    s.send(400, "text/plain", "Missing Destination header");
    return;
  }
  if (move && (protectedpaths::isBookProtectionSidecar(srcPath.c_str()) ||
               protectedpaths::isBookProtectionSidecar(dstPath.c_str()))) {
    s.send(403, "text/plain", "Protection sidecars must stay with their book");
    return;
  }
  if (move && bookmove::isBook(srcPath.c_str())) {
    if (srcPath != dstPath && !getOverwrite(s) && Storage.exists(dstPath.c_str())) {
      s.send(412, "text/plain", "Destination exists and Overwrite is F");
      return;
    }
    if (!transferadmission::tryBegin(false)) {
      s.send(503, "text/plain", "Transfer busy or recovery required");
      return;
    }
    const auto result = bookmove::move(srcPath.c_str(), dstPath.c_str());
    if (result == bookmove::Result::RecoveryRequired) {
      transferadmission::setRecoveryRequired();
      s.send(503, "text/plain", "Transfer recovery required");
      return;
    }
    transferadmission::end();
    if (result == bookmove::Result::Moved)
      s.send(srcPath == dstPath ? 204 : 201);
    else
      s.send(result == bookmove::Result::Conflict ? 409 : 500, "text/plain", "Could not move book and reading state");
    return;
  }
  HalStorage::ExclusiveStorage storage;
  HalFile source = Storage.open(srcPath.c_str());
  if (!source) {
    s.send(isPathDefinitelyAbsent(srcPath.c_str()) ? 404 : 500, "text/plain", "Source unavailable");
    return;
  }
  if (source.isDirectory()) {
    s.send(403, "text/plain", "Cannot copy or move directories");
    return;
  }
  if (!Storage.hasExactPathSpelling(srcPath.c_str(), false)) {
    s.send(409, "text/plain", "Source path spelling cannot be verified");
    return;
  }
  if (srcPath == dstPath) {
    s.send(204);
    return;
  }
  if (move && (referencedByReadingState(srcPath.c_str(), source) || !sourceWithoutState(srcPath.c_str()))) {
    s.send(409, "text/plain", "Source has reader state, sidecars, or cannot be checked");
    return;
  }
  const int slash = dstPath.lastIndexOf('/');
  if (slash > 0) {
    const String parentPath = dstPath.substring(0, slash);
    HalFile parent = Storage.open(parentPath.c_str());
    if (!parent || !parent.isDirectory() || !parent.close()) {
      s.send(409, "text/plain", "Destination parent unavailable");
      return;
    }
  }
  HalFile destination = Storage.open(dstPath.c_str());
  const bool existed = static_cast<bool>(destination);
  if (existed) {
    if (!getOverwrite(s)) {
      s.send(412, "text/plain", "Destination exists and Overwrite is F");
      return;
    }
    if (destination.isDirectory()) {
      s.send(409, "text/plain", "Destination is a directory");
      return;
    }
    // A failed FAT rename can leave two names sharing a cluster chain.
    const auto sourceCluster = source.firstCluster();
    const auto destinationCluster = destination.firstCluster();
    if (sourceCluster < 2 || destinationCluster < 2 || sourceCluster == destinationCluster || !destination.close()) {
      s.send(409, "text/plain", "Source and destination cannot be proven independent");
      return;
    }
  } else if (!isPathDefinitelyAbsent(dstPath.c_str())) {
    s.send(409, "text/plain", "Destination cannot be checked");
    return;
  }
  if (move && !invalidateSleepImageCache(srcPath.c_str())) {
    s.send(500, "text/plain", "Cannot clear sleep image cache");
    return;
  }
  if (!transferadmission::tryBegin(false)) {
    s.send(503, "text/plain", "Transfer busy or recovery required");
    return;
  }
  ProtectedFileReplacement replacement;
  const auto begin = replacement.begin(dstPath.c_str(), existed, isPathDefinitelyAbsent);
  if (begin != ProtectedFileReplacement::BeginResult::Ready) {
    if (begin == ProtectedFileReplacement::BeginResult::RecoveryRequired)
      transferadmission::setRecoveryRequired();
    else
      transferadmission::end();
    s.send(503, "text/plain", "Cannot start copy");
    return;
  }
  auto buffer = makeUniqueNoThrow<uint8_t[]>(4096);
  uint64_t remaining = source.fileSize64();
  bool ok = static_cast<bool>(buffer);
  TaskWatchdogYield watchdog;
  while (ok && remaining) {
    watchdog.tick();
    const auto count = static_cast<size_t>(std::min<uint64_t>(remaining, 4096));
    const int read = source.read(buffer.get(), count);
    if (read <= 0 || static_cast<size_t>(read) > count ||
        replacement.stagedFile().write(buffer.get(), read) != static_cast<size_t>(read)) {
      ok = false;
      break;
    }
    remaining -= static_cast<size_t>(read);
  }
  if (!source.close()) ok = false;
  if (!ok) {
    replacement.abort();
    if (ProtectedFileReplacement::recover(invalidateBookDerivedCache, isPathDefinitelyAbsent) ==
        ProtectedFileReplacement::RecoveryResult::RecoveryRequired)
      transferadmission::setRecoveryRequired();
    else
      transferadmission::end();
    s.send(500, "text/plain", "Source read or staged copy failed");
    return;
  }
  buffer.reset();
  const auto result = replacement.finishWebTransfer(invalidateBookDerivedCache, isPathDefinitelyAbsent);
  using Result = ProtectedFileReplacement::Result;
  if (result == Result::StateConflict) {
    transferadmission::end();
    s.send(409, "text/plain", "Destination has saved reading state or could not be checked");
    return;
  }
  if (result == Result::NotInstalled) {
    transferadmission::end();
    s.send(500, "text/plain", "Copy failed; storage may be full");
    return;
  }
  if (result != Result::Installed && result != Result::Unchanged) {
    transferadmission::setRecoveryRequired();
    s.send(503, "text/plain", "Transfer recovery required");
    return;
  }
  if ((move && library::isLibraryBookFile(srcPath.c_str())) ||
      (result == Result::Installed && library::isLibraryBookFile(dstPath.c_str())))
    library::markLibraryIndexDirty();
  if (move && !Storage.remove(srcPath.c_str())) {
    transferadmission::end();
    s.send(500, "text/plain", "Destination saved, but source could not be removed");
    return;
  }
  transferadmission::end();
  s.send(existed ? 204 : 201);
}

// ── LOCK / UNLOCK (dummy for client compatibility) ───────────────────────────

void WebDAVHandler::handleLock(WebServer& s) {
  String path = getRequestPath(s);
  LOG_DBG("DAV", "LOCK %s (dummy)", path.c_str());

  // Return a dummy lock token for client compatibility
  String xml =
      "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
      "<D:prop xmlns:D=\"DAV:\">\n"
      "<D:lockdiscovery><D:activelock>\n"
      "<D:locktype><D:write/></D:locktype>\n"
      "<D:lockscope><D:exclusive/></D:lockscope>\n"
      "<D:depth>infinity</D:depth>\n"
      "<D:owner><D:href>crosspoint</D:href></D:owner>\n"
      "<D:timeout>Second-3600</D:timeout>\n"
      "<D:locktoken><D:href>urn:uuid:dummy-lock-token</D:href></D:locktoken>\n"
      "<D:lockroot><D:href>/</D:href></D:lockroot>\n"
      "</D:activelock></D:lockdiscovery>\n"
      "</D:prop>\n";

  s.sendHeader("Lock-Token", "<urn:uuid:dummy-lock-token>");
  s.send(200, "application/xml; charset=\"utf-8\"", xml);
}

void WebDAVHandler::handleUnlock(WebServer& s) {
  LOG_DBG("DAV", "UNLOCK %s (dummy)", s.uri().c_str());
  s.send(204);
}

// ── Utility functions ────────────────────────────────────────────────────────

String WebDAVHandler::getRequestPath(WebServer& s) const {
  String uri = s.uri();
  String decoded = WebServer::urlDecode(uri);

  // Normalize using FsHelpers
  std::string normalized = FsHelpers::normalisePath(decoded.c_str());
  String result = normalized.c_str();

  if (result.isEmpty()) return "/";
  if (!result.startsWith("/")) result = "/" + result;

  // Remove trailing slash unless root
  if (result.length() > 1 && result.endsWith("/")) {
    result = result.substring(0, result.length() - 1);
  }

  return result;
}

String WebDAVHandler::getDestinationPath(WebServer& s) const {
  String dest = s.header("Destination");
  if (dest.isEmpty()) return "";

  // Extract path from full URL: http://host/path -> /path
  // Find the third slash (after http://)
  int schemeEnd = dest.indexOf("://");
  if (schemeEnd >= 0) {
    int pathStart = dest.indexOf('/', schemeEnd + 3);
    if (pathStart >= 0) {
      dest = dest.substring(pathStart);
    } else {
      dest = "/";
    }
  }

  String decoded = WebServer::urlDecode(dest);
  std::string normalized = FsHelpers::normalisePath(decoded.c_str());
  String result = normalized.c_str();

  if (result.isEmpty()) return "/";
  if (!result.startsWith("/")) result = "/" + result;

  // Remove trailing slash unless root
  if (result.length() > 1 && result.endsWith("/")) {
    result = result.substring(0, result.length() - 1);
  }

  return result;
}

void WebDAVHandler::urlEncodePath(const String& path, String& out) const {
  out = "";
  for (unsigned int i = 0; i < path.length(); i++) {
    char c = path.charAt(i);
    if (c == '/') {
      out += '/';
    } else if (c == ' ') {
      out += "%20";
    } else if (c == '%') {
      out += "%25";
    } else if (c == '#') {
      out += "%23";
    } else if (c == '?') {
      out += "%3F";
    } else if (c == '&') {
      out += "%26";
    } else if ((uint8_t)c > 127) {
      // Encode non-ASCII bytes
      char hex[4];
      snprintf(hex, sizeof(hex), "%%%02X", (uint8_t)c);
      out += hex;
    } else {
      out += c;
    }
  }
}

bool WebDAVHandler::isProtectedPath(const String& path) const {
  // Covers the credential stores' 8.3 aliases, which no segment check can map.
  if (protectedpaths::isSensitivePath(path.c_str())) return true;

  // Check every segment of the path, not just the last one.
  // This prevents access to e.g. /.hidden/somefile or /System Volume Information/foo
  int start = 0;
  while (start < (int)path.length()) {
    if (path.charAt(start) == '/') {
      start++;
      continue;
    }
    int end = path.indexOf('/', start);
    if (end == -1) end = path.length();

    // SdFat skips leading spaces and drops trailing dots and spaces when it
    // opens a name, so check the name it would actually open.
    int first = start;
    int last = end;
    while (first < last && path.charAt(first) == ' ') first++;
    if (path.charAt(first) == '.') return true;
    while (last > first && (path.charAt(last - 1) == '.' || path.charAt(last - 1) == ' ')) last--;
    String segment = path.substring(first, last);

    for (const auto* item : FsHelpers::HIDDEN_ITEMS) {
      if (segment.equals(item)) return true;
    }

    start = end + 1;
  }

  return false;
}

int WebDAVHandler::getDepth(WebServer& s) const {
  String depth = s.header("Depth");
  if (depth == "0") return 0;
  if (depth == "1") return 1;
  // "infinity" or missing → treat as 1 (Class 1 servers don't need to support infinity)
  return 1;
}

bool WebDAVHandler::getOverwrite(WebServer& s) const {
  String ow = s.header("Overwrite");
  if (ow == "F" || ow == "f") return false;
  return true;  // Default is T
}

String WebDAVHandler::getMimeType(const String& path) {
  if (FsHelpers::hasEpubExtension(path)) return "application/epub+zip";
  if (FsHelpers::checkFileExtension(path, ".pdf")) return "application/pdf";
  if (FsHelpers::hasTxtExtension(path)) return "text/plain";
  if (FsHelpers::checkFileExtension(path, ".html") || FsHelpers::checkFileExtension(path, ".htm")) return "text/html";
  if (FsHelpers::checkFileExtension(path, ".css")) return "text/css";
  if (FsHelpers::checkFileExtension(path, ".js")) return "application/javascript";
  if (FsHelpers::checkFileExtension(path, ".json")) return "application/json";
  if (FsHelpers::checkFileExtension(path, ".xml")) return "application/xml";
  if (FsHelpers::hasJpgExtension(path)) return "image/jpeg";
  if (FsHelpers::hasPngExtension(path)) return "image/png";
  if (FsHelpers::hasGifExtension(path)) return "image/gif";
  if (FsHelpers::checkFileExtension(path, ".svg")) return "image/svg+xml";
  if (FsHelpers::checkFileExtension(path, ".zip")) return "application/zip";
  if (FsHelpers::checkFileExtension(path, ".gz")) return "application/gzip";
  return "application/octet-stream";
}
