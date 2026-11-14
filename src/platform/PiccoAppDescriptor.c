#if defined(FREEINK_DEVICE_PICCO) && FREEINK_DEVICE_PICCO && !defined(SIMULATOR)

#include <esp_app_desc.h>
#include <esp_idf_version.h>
#include <sdkconfig.h>

#include "picco_image_version.h"

#define STRINGIFY_VALUE(x) #x
#define STRINGIFY(x) STRINGIFY_VALUE(x)

// Override the descriptor in the prebuilt framework, whose project version
// refers to the framework build rather than this firmware revision.
const esp_app_desc_t esp_app_desc __attribute__((section(".rodata_desc"), used)) = {
    .magic_word = ESP_APP_DESC_MAGIC_WORD,
#ifdef CONFIG_BOOTLOADER_APP_SECURE_VERSION
    .secure_version = CONFIG_BOOTLOADER_APP_SECURE_VERSION,
#endif
    .version = PICCO_IMAGE_VERSION,
    .project_name = "crosspoint-picco",
#ifdef CONFIG_APP_COMPILE_TIME_DATE
    .time = __TIME__,
    .date = __DATE__,
#endif
    .idf_ver =
        STRINGIFY(ESP_IDF_VERSION_MAJOR) "." STRINGIFY(ESP_IDF_VERSION_MINOR) "." STRINGIFY(ESP_IDF_VERSION_PATCH),
    .min_efuse_blk_rev_full = CONFIG_ESP_EFUSE_BLOCK_REV_MIN_FULL,
    .max_efuse_blk_rev_full = CONFIG_ESP_EFUSE_BLOCK_REV_MAX_FULL,
    .mmu_page_size = 31 - __builtin_clz(CONFIG_MMU_PAGE_SIZE),
};

_Static_assert(sizeof(PICCO_IMAGE_VERSION) <= sizeof(esp_app_desc.version), "Picco image version is too long");

#endif
