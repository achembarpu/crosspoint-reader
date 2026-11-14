# Picco backup and recovery procedure

Status: **one recovery round trip verified on the connected Picco**. Two 16 MiB
flash reads match, and the captured partition-table checksum verifies. After
verifying the live bootloader, partition table, recovery image, reader image,
and two fresh copies of boot selection against the backup, the OTA selection
region was erased. The device displayed the BOOX Recovery screen, and its
Restart action returned to CrossPoint. This single test does not validate other
devices, interrupted writes, or restoration from backup. A complete backup also requires a separately
verified microSD copy and independent storage. Do not flash the device merely
because this document exists. The device was previously
observed running CrossPoint; a flash dump taken now is a backup of its current
state, not necessarily a BOOX factory image.

The capture contains a checksum-valid `safeboot` application with BOOX-style
Recovery and SD-update strings. The captured bootloader differs from this
checkout's PlatformIO bootloader, but that comparison alone does not prove its
origin. CrossPoint explicitly excludes Picco from
its Power + Up SD-recovery shortcut. The ESP32 ROM download mode is separate
from the vendor recovery application and cannot draw the BOOX screen itself.

Restoring a BOOX-style recovery shortcut requires checking how the captured
bootloader selects `safeboot`, how that recovery returns to the app, and how a
failed transition is recovered. In the pinned ESP-IDF, selecting a factory
partition with `esp_ota_set_boot_partition()` erases the OTA-selection region;
it is a persistent flash operation. Do not invoke it on the device without a
separately reviewed procedure and authorization.

The captured `safeboot` application and the ESP32 ROM downloader are separate
programs. BOOX's browser installer can use the ROM transport when installing an
image; it does not follow that the ROM itself renders the recovery screen. An
e-ink panel may retain an earlier image without power, so the screen alone does
not identify which program is running. On this unit, the observed recovery and
Restart round trip did not reflash either firmware image; it did change boot
selection metadata.

The captured factory app contains `Recovery v1.0` and app/recovery boot-selection
messages. This is evidence that a BOOX-style recovery image remains in flash,
not proof of its origin. The live test confirmed successful operation with this
unit's current bootloader. Replacing the stock reader app removes its app-side behavior;
an earlier PlatformIO upload may also have replaced the bootloader as described
in issue #4248. The capture does not establish which happened on this device.

BOOX's [Picco firmware catalog](https://en-data.boox.com/api/firmware/nano/list?limit=0&sortBy=createdAt&order=-1)
listed version 1.0.5 (build 2959) when checked on 2026-11-14. Its download
is one checksum-valid ESP application image, not a complete flash image with
separate bootloader and `safeboot` partitions. The application contains the text
“Enter System Recovery Mode” and messages for verifying and selecting a
recovery partition. The captured `safeboot` image contains messages for selecting
and restarting the main app. The live test confirmed that transition on this
unit. Reinstalling the public
app update would replace CrossPoint and would not by itself restore a missing
bootloader or recovery partition. BOOX may be able to supply a suitable full
image; its availability and compatibility are not established.

The captured recovery image contains an SD update flow that scans `/update`
for `.bin` files. Installing a CrossPoint image through that flow has not been
tested. No flash-backup action was found in the recovery image. A computer can
reset the device from that screen into the ESP32 ROM interface; a full 16 MiB
ROM-only read from that interface was completed and checksummed on this Picco.
That snapshot differs from the earlier capture in the boot-selection region and
one NVS sector; the cause of the NVS change has not been identified.

The current [CrossPoint browser flasher](https://github.com/crosspoint-reader/crosspoint-tools/blob/master/src/lib/flasher.js)
has an app-only Picco path that preserves boot-selection data. If recovery is
selected when an app image is installed this way, the next boot can return to
BOOX Recovery; its Restart action selects the app on the tested recovery image.
The browser's debug page also has a full-flash save action, but leaves the
device in its download session after saving. Neither browser flow was exercised
on this Picco during the recovery test. The owner confirmed that holding Power
for about ten seconds exited ROM mode and returned to a responsive BOOX Recovery
screen; selecting Restart there returned to CrossPoint. The e-ink screen retained
the Recovery image during ROM mode, even though Recovery was not running.

On this host and Picco, esptool 5.3's default RAM helper reproducibly lost its
serial stream at particular flash ranges, including `0x9a000` and `0xa3000`.
The ROM-only read worked for the entire flash. The legacy helper read the
problem ranges at the default rate, but higher-rate tests also failed; it has
not been verified for a full backup. See [Espressif's related report](https://github.com/espressif/esptool/issues/1155).

The Developer menu's BOOX Recovery action checks the partition layout, verifies
the running reader image, and limits recovery to the exact bootloader and
recovery images used in the successful test above. It changes boot selection
only after confirmation. A selection error can still leave boot metadata partly
changed. In that case CrossPoint pauses software sleep, automatic silent restarts,
USB Drive and further recovery selection attempts until it restarts. Explicit restarts,
hardware resets, and power loss are still possible; do not assume that restarting
is safe. The on-device
action itself has not yet been tested on hardware. Supporting other bootloader or
recovery versions requires separate validation and an updated allowlist.

A foreground Power + Up shortcut alone is insufficient: short-power sleep can start before Up arrives,
and the USB charging sleep path blocks the normal input loop. The chord must
also handle startup-held buttons and avoid triggering a screenshot or page turn.

For a long Power hold, CrossPoint currently displays the sleep screen at its
normal sleep threshold, before the button is released. The Picco charger setup
attempts to configure an eight-second reset delay and a two-second power interruption.
The [SGM41562A/B datasheet](https://www.sg-micro.com/rect/assets/1c14fdb4-a0e1-4a7d-8dee-4edece2ef2b0/SGM41562A_SGM41562B.pdf)
describes this reset when its nINT input is held low. This is consistent with a
roughly ten-second forced restart, but the button-to-charger wiring and exact
charger variant have not been verified. The forced reset remains valuable when
firmware is unresponsive; a power cut can interrupt unsaved operations.

## What must be protected

- The internal flash contains the bootloader, partition table, NVS, boot
  selection data, recovery partition and application. NVS and other regions can
  contain device-specific settings or secrets. Flash security keys and eFuses
  are not included in a flash dump.
- The microSD card is separate. Books, settings, Wi-Fi credentials, progress,
  annotations, caches and other private files can be on it, including in hidden
  directories. Back it up separately before any experiment.
- A copy of the current flash and SD card is not proof of a working restore.
  A later full-flash restore could destroy newer settings or change device boot
  state. Encryption, secure boot, anti-rollback, or restricted download mode can
  prevent reads or make an image unusable. Keep device-specific dumps private;
  never commit them or share them as firmware.

## Prepare and identify

The Developer menu also offers USB download mode. It draws a CrossPoint USB
instruction screen before requesting the ESP32 ROM; that image can remain on
the e-ink panel after the ROM takes over. The on-device action itself has not
yet been tested on hardware. The computer-controlled procedure below is an
alternative. If no ROM port appears, stop and seek model-specific help; do not
attempt an erase or flash as a fallback.

1. Finish any book or file operation and save the reading position. Record the
   currently displayed firmware version and a private device identifier. Have a
   known-good data cable, stable power and enough free space for at least two
   full flash copies plus the SD card. Only connect the intended serial target.
2. Back up the entire microSD card, including hidden files, to a new private
   directory. Prefer a powered-off device and an external card reader mounted
   read-only; verify the device and volume before opening it. Copy without
   deleting the source, compare the file list, sizes and content hashes, and
   retain a second independent copy. Do not format or repair the card as part
   of this operation. If any file cannot be read or compared, stop and preserve
   the original. Do not expose private filenames or contents in shared logs.
3. BOOX's [firmware page](https://www.booxtiles.com/firmware) instructs users
   to hold Power and Up together for at least 10 seconds until its Recovery
   screen appears. On this Picco, that sequence restarted CrossPoint normally.
   Selecting the factory recovery partition manually did show BOOX Recovery;
   its Restart action returned to CrossPoint. The Developer menu action has not
   yet been tested on hardware. BOOX Recovery and ESP32-S3 ROM USB download
   mode are separate modes.
4. On this Picco, the native USB Serial/JTAG port was identified as Espressif
   VID `303a`, PID `1001`. One deliberate esptool `--before usb-reset` probe
   successfully entered ROM download mode and identified the ESP32-S3. The
   screen was blank; a blank screen alone does not prove the mode. This reset
   restarts the running reader and could interrupt work, so save first. Port
   paths and USB hardware vary; verify the target and method each time.
5. Confirm the serial port belongs to the intended Picco and a read-only ROM
   probe succeeds. Stop if the target, mode or security state is uncertain. Do
   not try arbitrary reset sequences, unlock, eFuse operations or flash writes
   as fallbacks. Even opening a serial port can change control lines or reset a
   device, despite esptool's `--before no-reset` and `--after no-reset` options.

## Read the current internal flash

With the correct native USB Serial/JTAG port verified and the reader idle, a
single deliberate ROM probe can enter download mode as follows. Substitute the
verified port; this restarts the reader. Save the output privately because it
can include device identifiers. A failed probe is a stop, not a reason to try
more aggressive options.

```sh
cd /Users/dev/Devel/projects/xpoint/crosspoint-dev
PICCO_PORT=/dev/cu.usbmodem21101
.cache/platformio/penv/bin/python .cache/platformio/packages/tool-esptoolpy/esptool.py \
  --chip esp32s3 --port "$PICCO_PORT" --before usb-reset --after no-reset \
  --no-stub --connect-attempts 1 get-security-info
```

These commands use the existing esptool 5.3.0 package in `crosspoint-dev`, speak
to the ROM rather than uploading a temporary stub, and do not intentionally
write persistent device storage. Probes and two matching full reads have been exercised
on this Picco; restoration remains untested. ROM-only reads operate in 64-byte blocks and can take a long time and
substantial host memory. Stop on any connection, security, identity or read error. Commands are for
macOS with a verified port; substitute the actual port and backup root. Run
the blocks in order in the same Bash or Zsh session so the variables and array
remain available.

```sh
cd /Users/dev/Devel/projects/xpoint/crosspoint-dev
PICCO_PORT=/dev/cu.usbmodem21101 # Verify again after entering download mode.
BACKUP=/Users/dev/Devel/projects/xpoint/backups/picco/$(date -u +%Y%m%dT%H%M%SZ)
ESPT=( "$PWD/.cache/platformio/penv/bin/python" "$PWD/.cache/platformio/packages/tool-esptoolpy/esptool.py"
       --chip esp32s3 --port "$PICCO_PORT" --before no-reset --after no-reset --no-stub --connect-attempts 1 )
(
  set -e
  umask 077
  mkdir -p "$(dirname "$BACKUP")"
  mkdir "$BACKUP" # A pre-existing name stops this block before opening any file.
  "${ESPT[@]}" version > "$BACKUP/tool-version.txt"
  "${ESPT[@]}" get-security-info > "$BACKUP/security-info.txt"
  "${ESPT[@]}" flash-id > "$BACKUP/flash-id.txt"
  echo "Probes completed; inspect them before continuing."
)
```

Continue only if the block exits successfully and prints its completion message;
otherwise retain the partial directory and choose a fresh name for any retry.
Inspect both results before continuing. Stop if the actual chip is not an
ESP32-S3, the flash size is not confidently identified as 16 MiB, security
state is unknown or restricted, or anything differs from expectations. Do not
use `--force` or bypass a restriction. `get-security-info` is not a dump of
secret keys; a complete interpretation of secure boot, encryption and
anti-rollback may need further read-only checks and vendor documentation.

The captured table on this Picco has a valid checksum and matches the 16 MiB
layout in `partitions_picco.csv`, including the application offset and size.
That is evidence for this capture, not a guarantee for other devices or future
firmware. Preserve the entire flash so the table and data can be inspected
without writing to the device.

Only after confirming those preconditions, perform two independent full reads
while the device remains in ROM mode. Esptool opens its output with overwrite
semantics, so the new directory and fresh filenames are important:

```sh
(
  set -e
  umask 077
  test -d "$BACKUP"
  test ! -e "$BACKUP/flash-a.bin"
  test ! -e "$BACKUP/flash-b.bin"
  test ! -e "$BACKUP/SHA256SUMS"
  "${ESPT[@]}" read-flash --flash-size 16MB 0x0 0x1000000 "$BACKUP/flash-a.bin"
  "${ESPT[@]}" read-flash --flash-size 16MB 0x0 0x1000000 "$BACKUP/flash-b.bin"
  test "$(wc -c < "$BACKUP/flash-a.bin" | tr -d ' ')" = 16777216
  test "$(wc -c < "$BACKUP/flash-b.bin" | tr -d ' ')" = 16777216
  cmp "$BACKUP/flash-a.bin" "$BACKUP/flash-b.bin"
  shasum -a 256 "$BACKUP/flash-a.bin" "$BACKUP/flash-b.bin" > "$BACKUP/SHA256SUMS"
  echo "The two flash reads match."
)
```

Every command must succeed. Compare the hashes in `$BACKUP/SHA256SUMS`, inspect the actual
partition table and image headers offline, and retain at least two protected
copies on independent storage. Record the result, date, exact device, observed
firmware, flash/security details, and hashes without publishing sensitive data.
Repeated matching reads establish byte-for-byte consistency only; they do not
prove that the flash was stock, unencrypted, complete, or recoverable.

## Leave download mode

After the reads finish, a non-flashing reset can be requested on the verified
port with the command below. The watchdog performs a full system reset; whether
this returns the reader to its usual screen must be checked physically.
The ordinary USB hard reset did not reliably exit download mode on this Picco;
Espressif documents a watchdog reset for this USB Serial/JTAG limitation. Its
return to the reader after the watchdog reset was confirmed by the owner. If
the usual reader does not appear, stop and seek model-specific help rather than
attempting erase or write commands. See [Espressif's reset limitations](https://docs.espressif.com/projects/esptool/en/latest/esp32s3/troubleshooting.html#leaving-download-mode-in-usb-serial-jtag-mode).

```sh
cd /Users/dev/Devel/projects/xpoint/crosspoint-dev
PICCO_PORT=/dev/cu.usbmodem21101 # Verify the intended port again.
.cache/platformio/penv/bin/python .cache/platformio/packages/tool-esptoolpy/esptool.py \
  --chip esp32s3 --port "$PICCO_PORT" --before no-reset --after watchdog-reset \
  --no-stub --connect-attempts 1 get-security-info
```

## Recovery decision and future flashing

This is an evidence-gathering procedure, not a validated restoration recipe.
Before authorizing a recovery or other high-risk flash write:

1. Confirm a verified, private SD backup and two matching device-specific flash
   reads, exact chip/flash/partition and security state, and the current and
   intended firmware images. Determine which data would be overwritten and how
   to preserve any newer data.
2. Obtain a model- and firmware-specific recovery path from BOOX and determine
   whether its bootloader, `safeboot` partition and app-only recovery method are
   actually intact on this unit. Verify the recovery image's provenance,
   compatibility, and cryptographic requirements. A matching flash dump alone
   is not evidence that writing it back will boot.
3. Describe the smallest proposed write and its failure and rollback paths for
   separate authorization. Do not assume an app-only update will repair a broken
   bootloader, NVS, partition table or recovery partition. If any prerequisite
   is unknown or inaccessible, stop and seek device-specific vendor guidance.

Never run `pio run -e picco -t upload`: [CrossPoint issue #4248](https://github.com/crosspoint-reader/crosspoint-reader/issues/4248)
documents that it can overwrite the vendor bootloader and part of NVS. Do not
erase the flash, write a full dump, use `--force`, or change eFuses as a recovery
shortcut. The upstream web flasher's app-only mode is not affected by that
specific issue; its recovery behavior and safety on this particular device have
not been established here.

References: [Espressif esptool basic commands](https://docs.espressif.com/projects/esptool/en/latest/esp32s3/esptool/basic-commands.html),
[reset options](https://docs.espressif.com/projects/esptool/en/latest/esp32s3/esptool/advanced-options.html),
[ESP32-S3 flash encryption](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/security/flash-encryption.html),
and this checkout's `partitions_picco.csv` and `docs/picco-local-development.md`.
