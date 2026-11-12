#include <gtest/gtest.h>

#include "network/ProtectedPaths.h"

using protectedpaths::isPluginPath;
using protectedpaths::isSensitivePath;

TEST(ProtectedPaths, BookProtectionSidecarsIncludeTemporaryFiles) {
  for (const char* name :
       {"/books/a.epub.key", "/books/a.epub.RIGHTS", "/books/a.epub.KEY.TMP", "/books/a.epub.rights.tmp"})
    EXPECT_TRUE(protectedpaths::isBookProtectionSidecar(name));
  EXPECT_FALSE(protectedpaths::isBookProtectionSidecar("/books/a.epub"));
  EXPECT_FALSE(protectedpaths::isBookProtectionSidecar("/books/keys.txt"));
}

TEST(ProtectedPaths, CredentialStoresAreSensitive) {
  EXPECT_TRUE(isSensitivePath("/.crosspoint/wifi.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/opds.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/koreader.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/wifi.json.tmp"));
  EXPECT_TRUE(isSensitivePath("/.CrossPoint/WIFI.json"));
}

TEST(ProtectedPaths, TransferRecoveryFilesAreSensitive) {
  EXPECT_TRUE(isSensitivePath("/.crosspoint/.transfer"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/.transfer/active.bak"));
  EXPECT_TRUE(isSensitivePath("/CROSSP~1/TRANSF~1/ACTIVE.BAK"));
}

TEST(ProtectedPaths, SpellingVariantsCannotDodgeTheMatch) {
  EXPECT_TRUE(isSensitivePath("/.crosspoint/./wifi.json"));
  EXPECT_TRUE(isSensitivePath("//.crosspoint//wifi.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/plugins/../wifi.json"));
  EXPECT_TRUE(isSensitivePath(".crosspoint/opds.json"));
}

TEST(ProtectedPaths, NamesSdFatWouldTrimOrAliasStillMatch) {
  EXPECT_TRUE(isSensitivePath("/.crosspoint/wifi.json."));
  EXPECT_TRUE(isSensitivePath("/.crosspoint./wifi.json"));
  EXPECT_TRUE(isSensitivePath("/ .crosspoint/ wifi.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint ./opds.json"));
  EXPECT_TRUE(isSensitivePath("/CROSSP~1/wifi.json"));
  EXPECT_TRUE(isSensitivePath("/.crosspoint/WIFI~1.JSO"));
  EXPECT_TRUE(isSensitivePath("/CROSSP~1/WIFI~1.JSO"));
  EXPECT_TRUE(isSensitivePath("/CROSSP~1"));                 // WebDAV PROPFIND would list the stores
  EXPECT_FALSE(isSensitivePath("/Books/Photos/IMG~1.JPG"));  // too deep to reach a store
  EXPECT_FALSE(isSensitivePath("/Books/a~b.epub"));
}

TEST(ProtectedPaths, EverythingElseStaysReachable) {
  EXPECT_FALSE(isSensitivePath("/.crosspoint/settings.json"));
  EXPECT_FALSE(isSensitivePath("/.crosspoint/library.idx"));
  EXPECT_FALSE(isSensitivePath("/.crosspoint/month-wallpaper.json"));
  EXPECT_FALSE(isSensitivePath("/.fonts/Noto/Noto_14.cpfont"));
  EXPECT_FALSE(isSensitivePath("/Books/wifi.json"));
}

TEST(ProtectedPaths, PluginPathRules) {
  EXPECT_FALSE(isPluginPath("/.crosspoint/plugins/../wifi.json"));
  EXPECT_FALSE(isPluginPath("/.crosspoint/./koreader.json"));
  EXPECT_FALSE(isPluginPath("relative/path"));
  EXPECT_FALSE(isPluginPath("/"));
  EXPECT_TRUE(isPluginPath("/.crosspoint/month-wallpaper.json"));
  EXPECT_TRUE(isPluginPath("/Books/new.epub"));
}

TEST(ProtectedPaths, PluginWritesCannotTargetReaderStateOrAliases) {
  using protectedpaths::isPluginWritePath;
  const std::string plugin = "/.crosspoint/plugins/example";
  EXPECT_TRUE(isPluginWritePath("/sleep.bmp", plugin));
  EXPECT_TRUE(isPluginWritePath(plugin + "/config.json", plugin));
  EXPECT_FALSE(isPluginWritePath("/.crosspoint/epub_123/progress.bin", plugin));
  EXPECT_FALSE(isPluginWritePath("/.crosspoint/plugins/other/config.json", plugin));
  EXPECT_FALSE(isPluginWritePath("/.fonts/Family/file.cpfont", plugin));
  EXPECT_FALSE(isPluginWritePath("/Books/book.epub.key", plugin));
  EXPECT_FALSE(isPluginWritePath("/Books/book.epub.rights.tmp", plugin));
  EXPECT_FALSE(isPluginWritePath("/Books/CHAPTE~1.TXT", plugin));
  EXPECT_FALSE(isPluginWritePath("/Books/child\\book.epub", plugin));
  EXPECT_FALSE(isPluginWritePath(std::string("/Books/a\0.epub", 14), plugin));
}

TEST(ProtectedPaths, PluginReplacementRequiresResolvedOwnerAndPreservesMetadata) {
  const std::string plugin = "/.crosspoint/plugins/example";
  EXPECT_TRUE(protectedpaths::mayReplacePluginFile(plugin + "/token.json", plugin));
  EXPECT_FALSE(protectedpaths::mayReplacePluginFile("/sleep.bmp", plugin));
  EXPECT_FALSE(protectedpaths::mayReplacePluginFile(plugin + "/config.json", {}));
  EXPECT_FALSE(protectedpaths::mayReplacePluginFile(plugin + "-other/config.json", plugin));
  EXPECT_FALSE(protectedpaths::mayReplacePluginFile(plugin + "/book.EPUB.META.JSON", plugin));
}
