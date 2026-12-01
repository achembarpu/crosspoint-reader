#include <CrossPointSettings.h>
#include <HalStorage.h>
#include <gtest/gtest.h>

#include "PluginLocations.h"
#include "PluginWebMetadata.h"

static void file(const std::string& path, const std::string& data = "") { fakeNodes[path] = {false, data}; }
static void dir(const std::string& path) { fakeNodes[path] = {true, ""}; }
static bool collect(const PluginLocations::Entry& e, void* context) {
  static_cast<std::vector<PluginLocations::Entry>*>(context)->push_back(e);
  return true;
}
TEST(PluginWeb, DiscoveryKeepsPriorityQuarantineAndNative) {
  fakeNodes.clear();
  SETTINGS.pluginsEnabled = true;
  for (const auto* root : PluginLocations::ROOTS) dir(root);
  dir("/.crosspoint/plugins/native");
  file("/.crosspoint/plugins/native/device.json");
  dir("/.crosspoint/plugins/duplicate");
  file("/.crosspoint/plugins/duplicate/plugin.js");
  dir("/plugins/duplicate");
  file("/plugins/duplicate/device.json");
  dir("/.crosspoint/plugins/blocked");
  file("/.crosspoint/plugins/blocked/.installing");
  dir("/plugins/blocked");
  file("/plugins/blocked/plugin.js");
  dir("/.crosspoint/plugins/empty");
  dir("/plugins/empty");
  file("/plugins/empty/plugin.js");
  dir("/.plugins/web");
  file("/.plugins/web/plugin.js");
  std::vector<PluginLocations::Entry> result;
  ASSERT_TRUE(PluginLocations::visitPlugins(collect, &result));
  ASSERT_EQ(result.size(), 3u);
  EXPECT_EQ(result[0].name, "duplicate");
  EXPECT_TRUE(result[0].hasPluginJs);
  EXPECT_FALSE(result[0].hasDevice);
  EXPECT_EQ(result[1].name, "native");
  EXPECT_TRUE(result[1].hasDevice);
  EXPECT_FALSE(result[1].hasPluginJs);
  EXPECT_EQ(result[2].name, "web");
  result.clear();
  SETTINGS.pluginsEnabled = false;
  ASSERT_TRUE(PluginLocations::visitPlugins(collect, &result));
  EXPECT_TRUE(result.empty());
}
TEST(PluginWeb, DiscoveryStreamsAndStopsWhenVisitorFails) {
  fakeNodes.clear();
  SETTINGS.pluginsEnabled = true;
  dir("/plugins");
  for (int i = 0; i < 200; ++i) {
    const auto path = "/plugins/plugin" + std::to_string(i);
    dir(path);
    file(path + "/plugin.js");
  }
  unsigned count = 0;
  auto visit = +[](const PluginLocations::Entry&, void* context) { return ++*static_cast<unsigned*>(context) < 3; };
  EXPECT_FALSE(PluginLocations::visitPlugins(visit, &count));
  EXPECT_EQ(count, 3u);
  count = 0;
  auto countAll = +[](const PluginLocations::Entry&, void* context) {
    ++*static_cast<unsigned*>(context);
    return true;
  };
  EXPECT_TRUE(PluginLocations::visitPlugins(countAll, &count));
  EXPECT_EQ(count, 200u);
}
TEST(PluginWeb, MetadataOverridesOnlyWhenReadableAndValid) {
  fakeNodes.clear();
  file("/metadata", R"({"title":"Browser title","version":"1.0","ignored":{"bulk":"value"}})");
  JsonDocument out;
  JsonObject obj = out.to<JsonObject>();
  obj["title"] = "default";
  HalFile good("/metadata");
  ASSERT_TRUE(PluginWebMetadata::apply(good, 65536, obj));
  EXPECT_STREQ(obj["title"], "Browser title");
  EXPECT_STREQ(obj["version"], "1.0");
  file("/device", R"({"title":"Native title","author":"Author"})");
  HalFile device("/device");
  ASSERT_TRUE(PluginWebMetadata::apply(device, 8192, obj));
  EXPECT_STREQ(obj["title"], "Native title");
  EXPECT_STREQ(obj["author"], "Author");
  file("/bad", R"({"title":"partial")");
  HalFile bad("/bad");
  EXPECT_FALSE(PluginWebMetadata::apply(bad, 65536, obj));
  EXPECT_STREQ(obj["title"], "Native title");
  HalFile unreadable("/metadata");
  unreadable.failRead = true;
  EXPECT_FALSE(PluginWebMetadata::apply(unreadable, 65536, obj));
  EXPECT_STREQ(obj["title"], "Native title");
  file("/huge", std::string("{\"title\":\"") + std::string(20000, 'x') + "\"}");
  HalFile huge("/huge");
  EXPECT_FALSE(PluginWebMetadata::apply(huge, 65536, obj));
  EXPECT_STREQ(obj["title"], "Native title");
  file("/large-ignored", std::string("{\"ignored\":\"") + std::string(50000, 'x') + "\",\"title\":\"small\"}");
  HalFile ignored("/large-ignored");
  ASSERT_TRUE(PluginWebMetadata::apply(ignored, 65536, obj));
  EXPECT_STREQ(obj["title"], "small");
  obj["title"] = "Native title";
  file("/long-trailing", std::string(R"({"title":"partial"})") + std::string(512, ' '));
  HalFile partial("/long-trailing");
  partial.failAfterReads = 1;
  EXPECT_FALSE(PluginWebMetadata::apply(partial, 65536, obj));
  EXPECT_STREQ(obj["title"], "Native title");
  file("/long-title", std::string("{\"title\":\"") + std::string(97, 'x') + "\"}");
  HalFile longTitle("/long-title");
  EXPECT_TRUE(PluginWebMetadata::apply(longTitle, 65536, obj));
  EXPECT_STREQ(obj["title"], "Native title");
  HalFile limited("/metadata");
  EXPECT_FALSE(PluginWebMetadata::apply(limited, 4, obj));
}
