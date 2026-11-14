#include "HalPiccoRecovery.h"

#include <BoardConfig.h>

#if FREEINK_DEVICE_PICCO
#include <HalPowerManager.h>
#include <esp_flash.h>
#include <esp_flash_encrypt.h>
#include <esp_image_format.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_secure_boot.h>
#include <mbedtls/sha256.h>

#include <cstring>

namespace {
bool bootSelectionUncertain = false;
// Recovery image verified on a Picco through recovery and back to the reader.
constexpr unsigned char TESTED_RECOVERY_HASH[32] = {
    0x9b, 0x9b, 0x49, 0x55, 0xb1, 0x0a, 0x06, 0x45, 0xfc, 0x46, 0x5b, 0x8d, 0x67, 0x6b, 0x05, 0x27,
    0x48, 0x06, 0x5f, 0xa6, 0x01, 0x20, 0x80, 0x8c, 0xca, 0x27, 0x76, 0xd0, 0x90, 0xdc, 0xdc, 0xa7,
};
constexpr unsigned char TESTED_BOOTLOADER_HASH[32] = {
    0x97, 0x43, 0xfe, 0x19, 0xa6, 0x0c, 0x55, 0xa0, 0x4a, 0xd6, 0x58, 0x99, 0xf6, 0xb5, 0x86, 0xd4,
    0xf8, 0x24, 0x1a, 0x4e, 0x03, 0x81, 0xea, 0x6e, 0x9e, 0x8c, 0x76, 0x53, 0x0e, 0x23, 0x79, 0x2a,
};

bool hasTestedBootloader() {
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  bool ok = mbedtls_sha256_starts(&sha, 0) == 0;
  unsigned char block[512];
  for (uint32_t offset = 0; ok && offset < 0x8000; offset += sizeof(block)) {
    ok = esp_flash_read(nullptr, block, offset, sizeof(block)) == ESP_OK &&
         mbedtls_sha256_update(&sha, block, sizeof(block)) == 0;
  }
  unsigned char hash[32];
  ok = ok && mbedtls_sha256_finish(&sha, hash) == 0 && std::memcmp(hash, TESTED_BOOTLOADER_HASH, sizeof(hash)) == 0;
  mbedtls_sha256_free(&sha);
  return ok;
}

bool matches(const esp_partition_t* partition, esp_partition_type_t type, esp_partition_subtype_t subtype,
             uint32_t address, uint32_t size, const char* label) {
  return partition && partition->type == type && partition->subtype == subtype && partition->address == address &&
         partition->size == size && std::strcmp(partition->label, label) == 0;
}

bool verifyImage(const esp_partition_t* partition, esp_image_metadata_t& image) {
  const esp_partition_pos_t position{partition->address, partition->size};
  return esp_image_verify(ESP_IMAGE_VERIFY, &position, &image) == ESP_OK;
}
}  // namespace
#endif

namespace HalPiccoRecovery {
SelectionResult select() {
#if FREEINK_DEVICE_PICCO
  if (bootSelectionUncertain) return SelectionResult::SelectionUncertain;
  if (!BoardConfig::isPicco() || esp_flash_encryption_enabled() || esp_secure_boot_enabled()) {
    return SelectionResult::Unavailable;
  }
  HalPowerManager::Lock powerLock;

  const auto* factory = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr);
  const auto* otadata = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, nullptr);
  const auto* app = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
  const auto* running = esp_ota_get_running_partition();
  const auto* boot = esp_ota_get_boot_partition();
  if (!matches(factory, ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, 0x20000, 0xc0000, "safeboot") ||
      !matches(otadata, ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, 0x15000, 0x2000, "otadata") ||
      !matches(app, ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, 0xe0000, 0xe70000, "app") ||
      !matches(running, ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, 0xe0000, 0xe70000, "app") ||
      !matches(boot, ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, 0xe0000, 0xe70000, "app")) {
    return SelectionResult::Unavailable;
  }

  esp_image_metadata_t image{};
  if (!hasTestedBootloader() || !verifyImage(app, image) || !verifyImage(factory, image) ||
      !image.image.hash_appended ||
      std::memcmp(image.image_digest, TESTED_RECOVERY_HASH, sizeof(TESTED_RECOVERY_HASH)) != 0) {
    return SelectionResult::Unavailable;
  }

  // The factory selection erases otadata; an error can leave it partly changed.
  if (esp_ota_set_boot_partition(factory) != ESP_OK) {
    bootSelectionUncertain = true;
    return SelectionResult::SelectionUncertain;
  }
  boot = esp_ota_get_boot_partition();
  if (!matches(boot, ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, 0x20000, 0xc0000, "safeboot")) {
    bootSelectionUncertain = true;
    return SelectionResult::SelectionUncertain;
  }
  return SelectionResult::Selected;
#else
  return SelectionResult::Unavailable;
#endif
}

bool selectionUncertain() {
#if FREEINK_DEVICE_PICCO
  return bootSelectionUncertain;
#else
  return false;
#endif
}
}  // namespace HalPiccoRecovery
