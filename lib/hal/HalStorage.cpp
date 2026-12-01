#include "HalStorage.h"

#include <Arduino.h>
#include <FS.h>  // need to be included before SdFat.h for compatibility with FS.h's File class
#include <Logging.h>
#include <SDCardManager.h>
#include <esp_heap_caps.h>
#include <esp_task_wdt.h>
#include <freertos/task.h>

#include "CheckedDestination.h"
#include "CheckedDirectory.h"
#if FREEINK_CAP_USB_MSC
#include <UsbMassStorage.h>
#endif

#include <cassert>
#include <cstring>
#include <new>
#include <string_view>

#if FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
#include "HalPerformanceTrace.h"
#define HAL_FILE_MEASURED_CALL(kind, method, ...)                                                \
  const auto traceStart = HalPerformanceTrace::ioStart();                                        \
  HalStorage::StorageLock lock;                                                                  \
  assert(impl != nullptr);                                                                       \
  const auto result = impl->file.method(__VA_ARGS__);                                            \
  if (traceStart) HalPerformanceTrace::ioEnd(HalPerformanceTrace::Io::kind, traceStart, result); \
  return result;
#else
#define HAL_FILE_MEASURED_CALL(kind, method, ...) HAL_FILE_WRAPPED_CALL(method, __VA_ARGS__)
#endif

#define SDCard SDCardManager::getInstance()

namespace {
class ScanWatchdog {
 public:
  static void service(void*) {
    // StorageLock serializes scans, including nested scans from visitors.
    // Sharing the budget also covers many individually short scans in a row.
    static uint32_t lastYield = 0;
    const uint32_t now = millis();
    if (now - lastYield < 100) return;
    if (esp_task_wdt_status(nullptr) == ESP_OK) esp_task_wdt_reset();
    vTaskDelay(1);
    lastYield = millis();
  }
};

#if FREEINK_CAP_USB_MSC
freeink::UsbMassStorage usbMassStorage;
#endif
}  // namespace

HalStorage HalStorage::instance;

HalStorage::HalStorage() {
  // Recursive so the same task can re-enter StorageLock without self-deadlock.
  // openFileForRead/Write take the lock and then assign to a HalFile&
  // out-param; if that out-param already held an Impl, its destructor takes
  // the lock again to close the prior FsFile under serialization (see
  // HalFile::Impl::~Impl below). Priority inheritance still applies to
  // recursive mutexes.
  storageMutex = xSemaphoreCreateRecursiveMutex();
  assert(storageMutex != nullptr);
}

// begin() and ready() are only called from setup, no need to acquire mutex for them

bool HalStorage::begin() { return SDCard.begin(); }

bool HalStorage::ready() const { return SDCard.ready(); }

// For the rest of the methods, we acquire the mutex to ensure thread safety

class HalStorage::StorageLock {
 public:
  StorageLock() { xSemaphoreTakeRecursive(HalStorage::getInstance().storageMutex, portMAX_DELAY); }
  ~StorageLock() { xSemaphoreGiveRecursive(HalStorage::getInstance().storageMutex); }
};

HalStorage::ExclusiveStorage::ExclusiveStorage() {
  xSemaphoreTakeRecursive(HalStorage::getInstance().storageMutex, portMAX_DELAY);
}
HalStorage::ExclusiveStorage::~ExclusiveStorage() { xSemaphoreGiveRecursive(HalStorage::getInstance().storageMutex); }

void HalStorage::prepareForDeepSleep() {
  StorageLock lock;
  SDCard.shutdown();
}

bool HalStorage::beginUsbDrive() {
#if FREEINK_CAP_USB_MSC
  StorageLock lock;
  auto* const blockDevice = SDCard.detachFilesystemForRawAccess();
  if (!blockDevice) {
    LOG_ERR("USB", "USB Drive requires a mounted SD filesystem");
    return false;
  }

  if (!usbMassStorage.begin(blockDevice)) {
    LOG_ERR("USB", "USB Drive MSC initialization failed");
    if (!SDCard.begin()) {
      LOG_ERR("USB", "Unable to remount SD card after USB Drive startup failure");
    }
    return false;
  }
  return true;
#else
  return false;
#endif
}

bool HalStorage::disconnectUsbDriveHost() {
#if FREEINK_CAP_USB_MSC
  StorageLock lock;
  return usbMassStorage.disconnectHost();
#else
  return false;
#endif
}

bool HalStorage::usbDriveHostSuspended() const {
#if FREEINK_CAP_USB_MSC
  StorageLock lock;
  return usbMassStorage.hostSuspended();
#else
  return false;
#endif
}

void HalStorage::endUsbDrive() {
#if FREEINK_CAP_USB_MSC
  StorageLock lock;
  usbMassStorage.end();
#endif
}

UsbDriveState HalStorage::usbDriveState() const {
#if FREEINK_CAP_USB_MSC
  StorageLock lock;
  switch (usbMassStorage.state()) {
    case freeink::UsbMassStorageState::WaitingForHost:
      return UsbDriveState::WaitingForHost;
    case freeink::UsbMassStorageState::Connected:
    case freeink::UsbMassStorageState::Accessed:
      return UsbDriveState::Connected;
    case freeink::UsbMassStorageState::Ejected:
      return UsbDriveState::Ejected;
    case freeink::UsbMassStorageState::Disconnected:
      return UsbDriveState::Disconnected;
    case freeink::UsbMassStorageState::IoError:
      return UsbDriveState::IoError;
    case freeink::UsbMassStorageState::Idle:
      break;
  }
#endif
  return UsbDriveState::Unsupported;
}

#define HAL_STORAGE_WRAPPED_CALL(method, ...) \
  HalStorage::StorageLock lock;               \
  return SDCard.method(__VA_ARGS__);

uint64_t HalStorage::sdTotalBytes() { HAL_STORAGE_WRAPPED_CALL(sdTotalBytes); }
bool HalStorage::sdUsedBytes(uint64_t& usedBytes) { HAL_STORAGE_WRAPPED_CALL(sdUsedBytes, usedBytes); }

std::vector<String> HalStorage::listFiles(const char* path, int maxFiles) {
  HAL_STORAGE_WRAPPED_CALL(listFiles, path, maxFiles);
}

String HalStorage::readFile(const char* path) { HAL_STORAGE_WRAPPED_CALL(readFile, path); }

bool HalStorage::readFileToStream(const char* path, Print& out, size_t chunkSize) {
  HAL_STORAGE_WRAPPED_CALL(readFileToStream, path, out, chunkSize);
}

size_t HalStorage::readFileToBuffer(const char* path, char* buffer, size_t bufferSize, size_t maxBytes) {
  HAL_STORAGE_WRAPPED_CALL(readFileToBuffer, path, buffer, bufferSize, maxBytes);
}

// Composed of already-locked HalStorage/HalFile operations; needs no
// StorageLock of its own.
bool HalStorage::readFileToString(const char* moduleName, const std::string& path, size_t cap, std::string& out) {
  out.clear();
  HalFile file;
  if (!openFileForRead(moduleName, path, file)) return false;
  if (file.isDirectory()) return false;
  const size_t size = file.fileSize();
  if (size == 0 || size > cap) return false;
  // string growth is a bare allocation under -fno-exceptions; probe first so
  // a large file on a fragmented heap fails soft instead of abort()ing.
  if (heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < size + 512) {
    LOG_ERR(moduleName, "readFileToString OOM: %u bytes for %s", static_cast<unsigned>(size), path.c_str());
    return false;
  }
  out.resize(size);
  return file.read(out.data(), size) == static_cast<int>(size);
}

bool HalStorage::writeFile(const char* path, const String& content) {
  HAL_STORAGE_WRAPPED_CALL(writeFile, path, content);
}

bool HalStorage::ensureDirectoryExists(const char* path) { HAL_STORAGE_WRAPPED_CALL(ensureDirectoryExists, path); }

class HalFile::Impl {
 public:
  Impl(FsFile&& fsFile) : file(std::move(fsFile)) {}
  // SdFat is not thread-safe; FsFile::close() touches SD/SPI and must run
  // under StorageLock or it races SdSpiCard::m_spiActive across tasks and
  // trips FreeRTOS's xTaskPriorityDisinherit assert. The FsFile member
  // destructor (DESTRUCTOR_CLOSES_FILE=1) will close() again after the lock
  // releases, but close() on an already-closed FsFile is a no-op. See SdFat
  // issue #518 and the HAL note in CLAUDE.md.
  ~Impl() {
    HalStorage::StorageLock lock;
    file.close();
  }
  FsFile file;
};

HalFile::HalFile() = default;
HalFile::HalFile(std::unique_ptr<Impl> impl) : impl(std::move(impl)) {}
HalFile::~HalFile() = default;
HalFile::HalFile(HalFile&&) = default;
HalFile& HalFile::operator=(HalFile&&) = default;

HalFile HalStorage::open(const char* path, const oflag_t oflag) {
  StorageLock lock;  // ensure thread safety for the duration of this function
  return HalFile(std::make_unique<HalFile::Impl>(SDCard.open(path, oflag)));
}

bool HalStorage::mkdir(const char* path, const bool pFlag) { HAL_STORAGE_WRAPPED_CALL(mkdir, path, pFlag); }

bool HalStorage::exists(const char* path) { HAL_STORAGE_WRAPPED_CALL(exists, path); }

bool HalStorage::remove(const char* path) { HAL_STORAGE_WRAPPED_CALL(remove, path); }
bool HalStorage::rename(const char* oldPath, const char* newPath) {
  HAL_STORAGE_WRAPPED_CALL(rename, oldPath, newPath);
}

bool HalStorage::replaceFile(const char* tmpPath, const char* path) {
  HAL_STORAGE_WRAPPED_CALL(replaceFile, tmpPath, path);
}

bool HalStorage::rmdir(const char* path) { HAL_STORAGE_WRAPPED_CALL(rmdir, path); }

bool HalStorage::visitDirectoryChecked(const char* path, DirectoryVisitor visitor, void* context) {
  StorageLock lock;
  if (!visitor) return false;
  auto name = std::unique_ptr<char[]>(new (std::nothrow) char[768]);
  if (!name) return false;
  FsFile directory = SDCard.open(path);
  if (!directory || !directory.isDirectory()) return false;
  const bool ok =
      checked_directory::visit(directory, SDCard.filesystemType(), name.get(), 768,
                               [&](const char* entry, bool isDir) { return visitor(entry, isDir, context); }, nullptr,
                               nullptr, false, {ScanWatchdog::service, nullptr});
  return directory.close() && ok;
}

bool HalStorage::findAsciiLongNamesChecked(const char* path, const char* const* names, size_t count, uint8_t& found, size_t maxEntries) {
  StorageLock lock;
  FsFile directory = SDCard.open(path);
  if (!directory || !directory.isDirectory()) return false;
  const bool ok = checked_directory::findAsciiLongNames(directory, SDCard.filesystemType(), names, count, found,
                                                        {ScanWatchdog::service, nullptr}, maxEntries);
  return directory.close() && ok;
}

bool HalStorage::visitDirectoryIdentitiesChecked(const char* path, DirectoryIdentityVisitor visitor, void* context, size_t maxEntries) {
  StorageLock lock;
  if (!visitor) return false;
  FsFile directory = SDCard.open(path);
  if (!directory || !directory.isDirectory()) return false;
  const bool ok = checked_directory::visitIdentities(
      directory, SDCard.filesystemType(),
      [&](bool isDir, uint32_t cluster, uint64_t size) { return visitor(isDir, cluster, size, context); },
      {ScanWatchdog::service, nullptr}, maxEntries);
  return directory.close() && ok;
}

bool HalStorage::isPathDefinitelyAbsent(const std::string& path) {
  if (!checked_destination::validAbsolutePath(path)) return false;
  const size_t slash = path.rfind('/');
  const std::string parent = slash == 0 ? "/" : path.substr(0, slash);
  StorageLock lock;
  FsFile directory = SDCard.open(parent.c_str());
  if (!directory || !directory.isDirectory()) return false;
  const bool absent = checked_destination::definitelyAbsent(
      directory, SDCard.filesystemType(), path.c_str() + slash + 1, parent == "/", {ScanWatchdog::service, nullptr});
  return directory.close() && absent;
}

bool HalStorage::isPathDefinitelyAbsentChecked(const char* path) {
  if (!path) return false;
  const size_t length = strnlen(path, 769);
  if (length > 768) return false;
  const std::string_view view(path, length);
  if (!checked_destination::validAbsolutePath(view)) return false;
  const size_t slash = view.rfind('/');
  const size_t parentLength = slash == 0 ? 1 : slash;
  auto parent = std::unique_ptr<char[]>(new (std::nothrow) char[parentLength + 1]);
  if (!parent) {
    LOG_ERR("HAL", "OOM: storage parent path (%u bytes)", static_cast<unsigned>(parentLength + 1));
    return false;
  }
  memcpy(parent.get(), path, parentLength);
  parent[parentLength] = '\0';
  StorageLock lock;
  FsFile directory = SDCard.open(parent.get());
  if (!directory || !directory.isDirectory()) return false;
  const bool absent = checked_destination::definitelyAbsent(directory, SDCard.filesystemType(), path + slash + 1,
                                                            slash == 0, {ScanWatchdog::service, nullptr});
  return directory.close() && absent;
}

bool HalStorage::arePathsDefinitelyAbsentChecked(const char* first, const char* second) {
  if (!first || !second) return false;
  const size_t firstLength = strnlen(first, 769);
  const size_t secondLength = strnlen(second, 769);
  if (firstLength > 768 || secondLength > 768) return false;
  const std::string_view firstView(first, firstLength), secondView(second, secondLength);
  if (!checked_destination::validAbsolutePath(firstView) || !checked_destination::validAbsolutePath(secondView))
    return false;
  const size_t slash = firstView.rfind('/');
  if (slash != secondView.rfind('/') || firstView.substr(0, slash) != secondView.substr(0, slash)) return false;
  const size_t parentLength = slash == 0 ? 1 : slash;
  auto parent = std::unique_ptr<char[]>(new (std::nothrow) char[parentLength + 1]);
  if (!parent) {
    LOG_ERR("HAL", "OOM: storage parent path (%u bytes)", static_cast<unsigned>(parentLength + 1));
    return false;
  }
  memcpy(parent.get(), first, parentLength);
  parent[parentLength] = '\0';
  auto name = std::unique_ptr<char[]>(new (std::nothrow) char[768]);
  if (!name) {
    LOG_ERR("HAL", "OOM: storage directory name (768 bytes)");
    return false;
  }
  StorageLock lock;
  FsFile directory = SDCard.open(parent.get());
  if (!directory || !directory.isDirectory()) return false;
  const bool absent = checked_destination::definitelyAbsentPair(directory, SDCard.filesystemType(), first + slash + 1,
                                                                second + slash + 1, name.get(), 768, slash == 0,
                                                                {ScanWatchdog::service, nullptr});
  return directory.close() && absent;
}

bool HalStorage::hasExactPathSpelling(const std::string& path, bool leafMayBeMissing) {
  StorageLock lock;
  return checked_destination::exactPath(path, SDCard.filesystemType(), leafMayBeMissing,
                                        [](const char* parent) { return SDCard.open(parent); },
                                        {ScanWatchdog::service, nullptr});
}

bool HalStorage::compareFatPaths(const std::string& first, const char* second, bool& same) const {
  if (!second || first.find('\0') != std::string::npos) return false;
  bool valid = true;
  same = checked_destination::equivalent(first.c_str(), second, valid);
  return valid;
}

bool HalStorage::openFileForRead(const char* moduleName, const char* path, HalFile& file) {
  StorageLock lock;  // ensure thread safety for the duration of this function
  FsFile fsFile;
  bool ok = SDCard.openFileForRead(moduleName, path, fsFile);
  file = HalFile(std::make_unique<HalFile::Impl>(std::move(fsFile)));
  return ok;
}

bool HalStorage::openFileForRead(const char* moduleName, const std::string& path, HalFile& file) {
  return openFileForRead(moduleName, path.c_str(), file);
}

bool HalStorage::openFileForRead(const char* moduleName, const String& path, HalFile& file) {
  return openFileForRead(moduleName, path.c_str(), file);
}

bool HalStorage::openFileForWrite(const char* moduleName, const char* path, HalFile& file) {
  StorageLock lock;  // ensure thread safety for the duration of this function
  FsFile fsFile;
  bool ok = SDCard.openFileForWrite(moduleName, path, fsFile);
  file = HalFile(std::make_unique<HalFile::Impl>(std::move(fsFile)));
  return ok;
}

bool HalStorage::openFileForWrite(const char* moduleName, const std::string& path, HalFile& file) {
  return openFileForWrite(moduleName, path.c_str(), file);
}

bool HalStorage::openFileForWrite(const char* moduleName, const String& path, HalFile& file) {
  return openFileForWrite(moduleName, path.c_str(), file);
}

bool HalStorage::removeDir(const char* path) { HAL_STORAGE_WRAPPED_CALL(removeDir, path); }

// HalFile implementation
// Allow doing file operations while ensuring thread safety via HalStorage's mutex.
// Please keep the list below in sync with the HalFile.h header

#define HAL_FILE_WRAPPED_CALL(method, ...) \
  HalStorage::StorageLock lock;            \
  assert(impl != nullptr);                 \
  return impl->file.method(__VA_ARGS__);

#define HAL_FILE_FORWARD_CALL(method, ...) \
  assert(impl != nullptr);                 \
  return impl->file.method(__VA_ARGS__);

void HalFile::flush() { HAL_FILE_WRAPPED_CALL(flush, ); }
bool HalFile::sync() { HAL_FILE_WRAPPED_CALL(sync, ); }
size_t HalFile::getName(char* name, size_t len) { HAL_FILE_WRAPPED_CALL(getName, name, len); }
size_t HalFile::size() { HAL_FILE_FORWARD_CALL(size, ); }          // already thread-safe, no need to wrap
size_t HalFile::fileSize() { HAL_FILE_FORWARD_CALL(fileSize, ); }  // already thread-safe, no need to wrap
uint32_t HalFile::firstCluster() { HAL_FILE_WRAPPED_CALL(firstCluster, ); }
uint64_t HalFile::fileSize64() { HAL_FILE_FORWARD_CALL(fileSize, ); }  // already thread-safe, no need to wrap
uint32_t HalFile::modificationTime() {
  HalStorage::StorageLock lock;
  uint16_t date = 0;
  uint16_t time = 0;
  if (!impl || !impl->file.getModifyDateTime(&date, &time) || date == 0) return 0;
  return (static_cast<uint32_t>(date) << 16) | time;
}
bool HalFile::seek(size_t pos) { HAL_FILE_MEASURED_CALL(Seek, seekSet, pos); }
bool HalFile::seek64(uint64_t pos) { HAL_FILE_MEASURED_CALL(Seek, seekSet, pos); }
bool HalFile::seekCur(int64_t offset) { HAL_FILE_MEASURED_CALL(Seek, seekCur, offset); }
bool HalFile::seekSet(size_t offset) { HAL_FILE_MEASURED_CALL(Seek, seekSet, offset); }
bool HalFile::truncate(const uint64_t length) { HAL_FILE_WRAPPED_CALL(truncate, length); }
int HalFile::available() const { HAL_FILE_WRAPPED_CALL(available, ); }
size_t HalFile::position() const { HAL_FILE_WRAPPED_CALL(position, ); }
int HalFile::read(void* buf, size_t count) { HAL_FILE_MEASURED_CALL(Read, read, buf, count); }
int HalFile::read() {
#if FREEINK_DEVICE_PICCO && !defined(SIMULATOR)
  const auto traceStart = HalPerformanceTrace::ioStart();
  HalStorage::StorageLock lock;
  assert(impl != nullptr);
  const int result = impl->file.read();
  if (traceStart) HalPerformanceTrace::ioEnd(HalPerformanceTrace::Io::Read, traceStart, result < 0 ? 0 : 1);
  return result;
#else
  HAL_FILE_WRAPPED_CALL(read, );
#endif
}
size_t HalFile::write(const uint8_t* buf, size_t count) { HAL_FILE_MEASURED_CALL(Write, write, buf, count); }
size_t HalFile::write(const void* buf, size_t count) { HAL_FILE_MEASURED_CALL(Write, write, buf, count); }
size_t HalFile::write(uint8_t b) { HAL_FILE_MEASURED_CALL(Write, write, b); }
bool HalFile::rename(const char* newPath) { HAL_FILE_WRAPPED_CALL(rename, newPath); }
bool HalFile::isDirectory() const { HAL_FILE_FORWARD_CALL(isDirectory, ); }  // already thread-safe, no need to wrap
void HalFile::rewindDirectory() { HAL_FILE_WRAPPED_CALL(rewindDirectory, ); }
bool HalFile::close() { HAL_FILE_WRAPPED_CALL(close, ); }
HalFile HalFile::openNextFile() {
  HalStorage::StorageLock lock;
  assert(impl != nullptr);
  return HalFile(std::make_unique<Impl>(impl->file.openNextFile()));
}
bool HalFile::isOpen() const { return impl != nullptr && impl->file.isOpen(); }  // already thread-safe, no need to wrap
HalFile::operator bool() const { return isOpen(); }
