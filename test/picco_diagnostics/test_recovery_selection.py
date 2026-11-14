"""Exercise Picco recovery preflight without access to device flash."""

from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class RecoverySelectionTest(unittest.TestCase):
    def test_preflight_and_selection_failures(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            (tmp / "mbedtls").mkdir()
            headers = {
                "BoardConfig.h": "#define FREEINK_DEVICE_PICCO 1\nnamespace BoardConfig { bool isPicco(); }\n",
                "HalPowerManager.h": "struct HalPowerManager { struct Lock { ~Lock() {} }; };\n",
                "esp_partition.h": r'''
#pragma once
#include <cstdint>
using esp_partition_type_t = int;
using esp_partition_subtype_t = int;
constexpr int ESP_PARTITION_TYPE_APP = 0, ESP_PARTITION_TYPE_DATA = 1;
constexpr int ESP_PARTITION_SUBTYPE_APP_FACTORY = 0, ESP_PARTITION_SUBTYPE_APP_OTA_0 = 16;
constexpr int ESP_PARTITION_SUBTYPE_DATA_OTA = 0;
constexpr int ESP_OK = 0;
struct esp_partition_t { int type, subtype; uint32_t address, size; const char* label; };
const esp_partition_t* esp_partition_find_first(int, int, const char*);
''',
                "esp_image_format.h": r'''
#pragma once
#include <cstdint>
struct esp_partition_pos_t { uint32_t offset, size; };
struct esp_image_metadata_t { struct { bool hash_appended; } image; unsigned char image_digest[32]; };
constexpr int ESP_IMAGE_VERIFY = 0;
int esp_image_verify(int, const esp_partition_pos_t*, esp_image_metadata_t*);
''',
                "esp_ota_ops.h": r'''
#pragma once
#include "esp_partition.h"
const esp_partition_t* esp_ota_get_running_partition();
const esp_partition_t* esp_ota_get_boot_partition();
int esp_ota_set_boot_partition(const esp_partition_t*);
''',
                "esp_flash.h": "#include <cstdint>\nint esp_flash_read(void*, void*, uint32_t, uint32_t);\n",
                "esp_flash_encrypt.h": "bool esp_flash_encryption_enabled();\n",
                "esp_secure_boot.h": "bool esp_secure_boot_enabled();\n",
                "mbedtls/sha256.h": r'''
#pragma once
#include <cstddef>
struct mbedtls_sha256_context {};
void mbedtls_sha256_init(mbedtls_sha256_context*);
int mbedtls_sha256_starts(mbedtls_sha256_context*, int);
int mbedtls_sha256_update(mbedtls_sha256_context*, const unsigned char*, size_t);
int mbedtls_sha256_finish(mbedtls_sha256_context*, unsigned char*);
void mbedtls_sha256_free(mbedtls_sha256_context*);
''',
            }
            for name, contents in headers.items():
                (tmp / name).write_text(contents)
            (tmp / "check.cpp").write_text(r'''
#include <cassert>
#include <cstring>
#include "HalPiccoRecovery.h"
#include "esp_partition.h"
#include "esp_image_format.h"
#include "mbedtls/sha256.h"

using HalPiccoRecovery::SelectionResult;
const unsigned char bootHash[32] = {
  0x97,0x43,0xfe,0x19,0xa6,0x0c,0x55,0xa0,0x4a,0xd6,0x58,0x99,0xf6,0xb5,0x86,0xd4,
  0xf8,0x24,0x1a,0x4e,0x03,0x81,0xea,0x6e,0x9e,0x8c,0x76,0x53,0x0e,0x23,0x79,0x2a};
const unsigned char recoveryHash[32] = {
  0x9b,0x9b,0x49,0x55,0xb1,0x0a,0x06,0x45,0xfc,0x46,0x5b,0x8d,0x67,0x6b,0x05,0x27,
  0x48,0x06,0x5f,0xa6,0x01,0x20,0x80,0x8c,0xca,0x27,0x76,0xd0,0x90,0xdc,0xdc,0xa7};
esp_partition_t app{0,16,0xe0000,0xe70000,"app"};
esp_partition_t factory{0,0,0x20000,0xc0000,"safeboot"};
esp_partition_t ota{1,0,0x15000,0x2000,"otadata"};
bool picco=true, encrypted=false, secure=false, bootHashOk=true, appOk=true, recoveryOk=true;
bool appended=true, recoveryHashOk=true, setOk=true, postMismatch=false;
int setCalls=0, bootReads=0;
const esp_partition_t* boot=&app;
namespace BoardConfig { bool isPicco() { return picco; } }
bool esp_flash_encryption_enabled() { return encrypted; }
bool esp_secure_boot_enabled() { return secure; }
const esp_partition_t* esp_partition_find_first(int t, int s, const char*) {
  if (t==1) return &ota;
  return s==0 ? &factory : &app;
}
const esp_partition_t* esp_ota_get_running_partition() { return &app; }
const esp_partition_t* esp_ota_get_boot_partition() { return boot; }
int esp_ota_set_boot_partition(const esp_partition_t* p) {
  assert(p==&factory); ++setCalls;
  if (!setOk) return 1;
  if (!postMismatch) boot=&factory;
  return 0;
}
int esp_image_verify(int, const esp_partition_pos_t* p, esp_image_metadata_t* m) {
  if (p->offset==app.address) return appOk ? 0 : 1;
  if (!recoveryOk) return 1;
  m->image.hash_appended=appended;
  std::memcpy(m->image_digest,recoveryHash,32);
  if (!recoveryHashOk) m->image_digest[0]^=1;
  return 0;
}
int esp_flash_read(void*, void*, uint32_t, uint32_t) { ++bootReads; return 0; }
void mbedtls_sha256_init(mbedtls_sha256_context*) {}
int mbedtls_sha256_starts(mbedtls_sha256_context*,int) { return 0; }
int mbedtls_sha256_update(mbedtls_sha256_context*,const unsigned char*,size_t) { return 0; }
int mbedtls_sha256_finish(mbedtls_sha256_context*,unsigned char* out) {
  std::memcpy(out,bootHash,32); if (!bootHashOk) out[0]^=1; return 0;
}
void mbedtls_sha256_free(mbedtls_sha256_context*) {}

void unavailable() { assert(HalPiccoRecovery::select()==SelectionResult::Unavailable); assert(setCalls==0); }
int main(int argc, char** argv) {
  assert(argc==2);
  picco=false; unavailable(); picco=true;
  encrypted=true; unavailable(); encrypted=false;
  secure=true; unavailable(); secure=false;
  ota.address++; unavailable(); ota.address--;
  factory.size--; unavailable(); factory.size++;
  boot=&factory; unavailable(); boot=&app;
  bootHashOk=false; unavailable(); bootHashOk=true;
  appOk=false; unavailable(); appOk=true;
  recoveryOk=false; unavailable(); recoveryOk=true;
  appended=false; unavailable(); appended=true;
  recoveryHashOk=false; unavailable(); recoveryHashOk=true;
  assert(!HalPiccoRecovery::selectionUncertain());
  if (argv[1][0]=='s') {
    assert(HalPiccoRecovery::select()==SelectionResult::Selected); assert(setCalls==1);
    assert(!HalPiccoRecovery::selectionUncertain());
  } else {
    setOk=argv[1][0]!='f'; postMismatch=argv[1][0]=='m';
    assert(HalPiccoRecovery::select()==SelectionResult::SelectionUncertain); assert(setCalls==1);
    assert(HalPiccoRecovery::selectionUncertain());
    assert(HalPiccoRecovery::select()==SelectionResult::SelectionUncertain); assert(setCalls==1);
  }
  assert(bootReads>0);
}
''')
            executable = tmp / "selection-test"
            subprocess.run([
                "c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                "-I", str(ROOT / "lib/hal"), str(ROOT / "lib/hal/HalPiccoRecovery.cpp"),
                str(tmp / "check.cpp"), "-o", str(executable),
            ], check=True)
            for case in ("success", "failure", "mismatch"):
                subprocess.run([str(executable), case], check=True)


if __name__ == "__main__":
    unittest.main()
