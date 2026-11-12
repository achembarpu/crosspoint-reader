#pragma once

#include <string.h>
#include <strings.h>

#include <initializer_list>
#include <string>

// Credential stores no web request (file manager, plugin endpoints) or plugin
// manifest may read or write: their passwords are obfuscated with a device
// key, so the files must stay on the device. Mirrors the getFilePath() of
// WifiCredentialStore, OpdsServerStore and KOReaderCredentialStore. Prefix
// match, so the stores' temp/backup siblings are covered too.
namespace protectedpaths {

inline bool isBookProtectionSidecar(const char* path) {
  if (!path) return false;
  const size_t pathLength = strlen(path);
  for (const char* suffix : {".key", ".rights", ".key.tmp", ".rights.tmp"}) {
    const size_t suffixLength = strlen(suffix);
    if (pathLength >= suffixLength && !strcasecmp(path + pathLength - suffixLength, suffix)) return true;
  }
  return false;
}

inline constexpr const char* SENSITIVE_FILES[] = {"/.crosspoint/wifi.json", "/.crosspoint/opds.json",
                                                  "/.crosspoint/koreader.json", "/.crosspoint/.transfer",
                                                  "/.crosspoint/.lcp"};

// SdFat also opens a name by its generated 8.3 alias (".crosspoint" is
// CROSSP~1), which no spelling check can map back to the long name.
inline bool isShortAlias(const char* first, const char* last) {
  const char* tilde = static_cast<const char*>(memchr(first, '~', static_cast<size_t>(last - first)));
  if (!tilde || tilde + 1 >= last || tilde[1] < '0' || tilde[1] > '9') return false;
  const char* dot = static_cast<const char*>(memchr(first, '.', static_cast<size_t>(last - first)));
  const size_t base = static_cast<size_t>((dot ? dot : last) - first);
  const size_t ext = dot ? static_cast<size_t>(last - dot - 1) : 0;
  return base <= 8 && ext <= 3;
}

inline bool isSensitivePath(const char* path) {
  // Canonicalise first ("//", "/./" and ".." would otherwise dodge the prefix
  // match while still opening the same file).
  std::string canon;
  canon.reserve(strlen(path) + 1);
  int depth = 0;
  for (const char* seg = path; *seg;) {
    while (*seg == '/') seg++;
    const char* end = strchr(seg, '/');
    const size_t len = end ? static_cast<size_t>(end - seg) : strlen(seg);
    if (len == 2 && seg[0] == '.' && seg[1] == '.') {
      const size_t slash = canon.rfind('/');
      canon.erase(slash == std::string::npos ? 0 : slash);
      if (depth > 0) depth--;
    } else {
      // SdFat skips leading spaces and drops trailing dots and spaces when it
      // opens a name, so compare the name it would actually open.
      const char* first = seg;
      const char* last = seg + len;
      while (first < last && *first == ' ') first++;
      while (last > first && (last[-1] == '.' || last[-1] == ' ')) last--;
      // The stores sit two levels deep; an alias further down cannot reach one.
      if (depth < 2 && isShortAlias(first, last)) return true;
      if (first < last) {
        canon += '/';
        canon.append(first, static_cast<size_t>(last - first));
        depth++;
      }
    }
    seg += len;
  }
  for (const char* file : SENSITIVE_FILES) {
    // FAT names are case-insensitive.
    if (strncasecmp(canon.c_str(), file, strlen(file)) == 0) return true;
  }
  return false;
}

// A plugin-supplied path (web request or device.json): absolute, no parent
// refs, not a credential store.
inline bool isPluginPath(const std::string& p) {
  return p.size() > 1 && p[0] == '/' && p.find("..") == std::string::npos && !isSensitivePath(p.c_str());
}

// Background and browser plugin writes must not address reader-owned hidden
// state or protection sidecars. A plugin's own directory is the only hidden
// subtree it may write; pluginDir must already be resolved by the caller.
inline bool isPluginWritePath(const std::string& path, const std::string& pluginDir = {}) {
  if (!isPluginPath(path) || path.find('\0') != std::string::npos || path.back() == '/' ||
      isBookProtectionSidecar(path.c_str()))
    return false;
  const bool inPluginDir = !pluginDir.empty() && path.size() > pluginDir.size() &&
                           path.compare(0, pluginDir.size(), pluginDir) == 0 && path[pluginDir.size()] == '/';
  for (size_t start = 1; start < path.size();) {
    const size_t slash = path.find('/', start);
    const size_t end = slash == std::string::npos ? path.size() : slash;
    if (end == start || path[start] == ' ' || path[end - 1] == ' ' || path[end - 1] == '.' ||
        (!inPluginDir && path[start] == '.') || isShortAlias(path.data() + start, path.data() + end))
      return false;
    for (size_t i = start; i < end; ++i) {
      const unsigned char c = static_cast<unsigned char>(path[i]);
      if (c < 0x20 || c == 0x7f || strchr("\\\"*:<>?|", c)) return false;
    }
    start = end + 1;
  }
  return true;
}

// A resolved plugin owns its own directory, but book metadata sidecars may
// carry user data even there. Without ownership evidence, only create files.
inline bool mayReplacePluginFile(const std::string& path, const std::string& pluginDir) {
  constexpr char suffix[] = ".meta.json";
  const size_t suffixLength = sizeof(suffix) - 1;
  if (path.size() >= suffixLength && !strcasecmp(path.c_str() + path.size() - suffixLength, suffix)) return false;
  return !pluginDir.empty() && path.size() > pluginDir.size() && path.compare(0, pluginDir.size(), pluginDir) == 0 &&
         path[pluginDir.size()] == '/';
}

}  // namespace protectedpaths
