"""Run the production WebDAV PUT callbacks with a failing staged-file close."""

import os
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / "src/network/WebDAVHandler.cpp").read_text()


def method(signature: str) -> str:
    return signature + source.split(signature, 1)[1].split("\n}\n", 1)[0] + "\n}\n"


raw_method = method("void WebDAVHandler::raw(WebServer& server, const String& uri, HTTPRaw& raw)")
put_method = method("void WebDAVHandler::handlePut(WebServer& s)")

harness = r"""
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>

#define LOG_DBG(...) ((void)0)
#define LOG_ERR(...) ((void)0)

struct String : std::string {
  using std::string::string;
  String(const std::string& value) : std::string(value) {}
  int lastIndexOf(char c) const {
    const auto pos = rfind(c);
    return pos == npos ? -1 : static_cast<int>(pos);
  }
  String substring(int first, int last) const { return substr(first, last - first); }
  bool isEmpty() const { return empty(); }
};
String operator+(const String& left, const char* right) {
  return static_cast<const std::string&>(left) + right;
}

struct FakeStorage;
struct HalFile {
  String path;
  bool opened = false;
  explicit operator bool() const { return opened; }
  bool close();
  size_t write(const uint8_t* bytes, size_t len);
  bool isDirectory() const { return false; }
  bool rename(const char* destination);
};
struct FakeStorage {
  std::map<std::string, std::string> files;
  bool failClose = false;
  bool failWrite = false;
  bool removedOriginal = false;
  bool exists(const char* path) { return std::string(path) == "/books" || files.count(path) != 0; }
  bool remove(const char* path) {
    if (std::string(path) == "/books/novel.epub") removedOriginal = true;
    return files.erase(path) != 0;
  }
  HalFile open(const char* path) { return {String(path), exists(path)}; }
  bool replaceFile(const char* staged, const char* destination) {
    auto entry = files.extract(staged);
    if (!entry) return false;
    remove(destination);
    entry.key() = destination;
    files.insert(std::move(entry));
    return true;
  }
  bool openFileForWrite(const char*, const String& path, HalFile& file) {
    files[path] = "";
    file = {path, true};
    return true;
  }
} Storage;
bool HalFile::close() {
  opened = false;
  return !(Storage.failClose && path == "/books/novel.epub.davtmp");
}
size_t HalFile::write(const uint8_t* bytes, size_t len) {
  if (Storage.failWrite) return 0;
  Storage.files[path].append(reinterpret_cast<const char*>(bytes), len);
  return len;
}
bool HalFile::rename(const char* destination) {
  Storage.files[destination] = Storage.files[path];
  Storage.files.erase(path);
  path = destination;
  return true;
}
void resetTaskWatchdogIfSubscribed() {}
int clearedCaches = 0;
void clearBookCache(const char*) { ++clearedCaches; }
void sleepImageChanged(const char*) {}
namespace library {
bool isLibraryBookFile(const char*) { return true; }
void markLibraryIndexDirty() {}
}
enum RawStatus { RAW_START, RAW_WRITE, RAW_END, RAW_ABORTED };
struct HTTPRaw {
  RawStatus status;
  const uint8_t* buf = nullptr;
  size_t currentSize = 0;
  size_t totalSize = 0;
};
struct WebServer {
  String path = "/books/novel.epub";
  int response = 0;
  void send(int code, const char* = nullptr, const char* = nullptr) { response = code; }
};
struct WebDAVHandler {
  HalFile _putFile;
  String _putPath;
  bool _putOk = false;
  bool _putExisted = false;
  String getRequestPath(WebServer& s) const { return s.path; }
  bool isProtectedPath(const String&) const { return false; }
  void raw(WebServer& server, const String& uri, HTTPRaw& raw);
  void handlePut(WebServer& server);
};
""" + raw_method + put_method + r"""
void upload(bool original, bool failedClose, bool failedWrite) {
  Storage = {};
  Storage.failClose = failedClose;
  Storage.failWrite = failedWrite;
  clearedCaches = 0;
  if (original) Storage.files["/books/novel.epub"] = "old book";
  WebServer server;
  WebDAVHandler handler;
  const uint8_t bytes[] = {'n', 'e', 'w'};
  HTTPRaw start{RAW_START};
  HTTPRaw write{RAW_WRITE, bytes, sizeof(bytes), sizeof(bytes)};
  HTTPRaw end{RAW_END, nullptr, 0, sizeof(bytes)};
  handler.raw(server, "", start);
  handler.raw(server, "", write);
  handler.raw(server, "", end);
  handler.handlePut(server);

  if (failedClose || failedWrite) {
    assert(server.response == 500);
    assert(!Storage.removedOriginal);
    assert(clearedCaches == 0);
    assert(Storage.files.count("/books/novel.epub") == (original ? 1U : 0U));
    if (original) assert(Storage.files["/books/novel.epub"] == "old book");
  } else {
    assert(server.response == (original ? 204 : 201));
    assert(Storage.files["/books/novel.epub"] == "new");
    assert(clearedCaches == 1);
  }
}
int main() {
  upload(true, true, false);
  upload(false, true, false);
  upload(true, false, true);
  upload(true, false, false);
  upload(false, false, false);
}
"""

with tempfile.TemporaryDirectory(prefix="webdav-put-close-") as directory:
    work = Path(directory)
    (work / "test.cpp").write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O2", str(work / "test.cpp"),
                    "-o", str(work / "test")], check=True)
    subprocess.run([str(work / "test")], check=True)
print("WebDAV PUT rejects failed closes without replacing the original")
