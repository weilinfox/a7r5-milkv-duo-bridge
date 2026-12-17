# USB Fastboot & Workflow Layer for Milk-V Duo (CV1800B / Duo 256M)

Linux USB Fastboot transport, safety-hardened protocol CLI, and Python 3 workflow orchestrator for communicating with a RAM-booted Sony A7R V (`VID=0x18d1, PID=0x4ee0, Class=255, SubClass=66, Protocol=3`) from a **Milk-V Duo (CV1800B / Duo 256M)** running Buildroot Linux (musl libc).

## Architecture & Zero-Dependency Design

Minimal Buildroot Linux images on Milk-V Duo frequently omit `libusb-1.0` and OpenSSL. This subsystem avoids all third-party runtime dependencies:

| Component | Path | Purpose |
|---|---|---|
| Zero-dependency USB backend | `c/usb_usbfs.c` | Scans `/sys/bus/usb/devices/` for a unique `18d1:4ee0`, opens `/dev/bus/usb/<bus>/<dev>`, calls `USBDEVFS_SETCONFIGURATION`, parses raw USB descriptors for interface `255/66/3` + Bulk IN/OUT endpoints, claims the interface, performs chunked `USBDEVFS_BULK` (`<= 16 KiB` kernel limit) ioctls directly via `<linux/usbdevice_fs.h>`, and auto-clears endpoint stalls via `USBDEVFS_CLEAR_HALT` on `EPIPE`. |
| Optional `libusb-1.0` backend | `c/usb_libusb.c` | Drop-in alternative implementing `c/usb_transport.h` when `libusb-1.0` is available. |
| Standalone SHA-256 & SHA-512 | `c/sha256.h`, `c/sha256.c`, `c/sha512.h`, `c/sha512.c` | FIPS 180-4 SHA-256 + SHA-512 with zero OpenSSL/external library dependencies. |
| Fastboot protocol & safety layer | `c/fastboot_proto.h`, `c/fastboot_proto.c` | Strict command allowlist (`MODE_READONLY` default vs `MODE_WRITE_SLOTS`), `statvfs()` free-space pre-check (`total + 16 MiB` margin), atomic `.part.<pid>` staging with unconditional **SHA-256 + SHA-512** wire-vs-cold-disk-readback verification, no-overwrite commit on final `OKAY`, SHA-256 pinned sparse download guard (`<= 512 KiB`), single-use `download:` -> `flash:nflasha2` state machine, and `oem darwin` watchdog quiescent checker. |
| CLI binary | `c/r5_fastboot_cli.c` | Unbuffered command-line interface exposing `--configure-only`, `--wait-ms`, `--timeout-ms`, `--check-darwin`, and explicit write-slot opt-in flags. |
| Workflow orchestrator | `python/r5_duo_workflow.py` | Python 3 standard-library-only orchestrator (`backup`, `inspect`, `selfcheck`) with zero third-party dependencies. |
| Host unit tests | `tests/test_fastboot_proto.c` | Runs on macOS or Linux host with a mock USB transport (`-Wall -Wextra -Werror`). |

## Safety Modes

### `MODE_READONLY` (Default)
All commands are validated against a strict allowlist before USB is opened:
- **Allowed**: `getvar:*`, `oem help`, `oem partition`, `oem cetus`, `oem cetus dumpbrom`, `oem cetus dumpnor`, `oem cetus dumpnor:*`, `oem darwin`, `oem dumpbrom`, `oem dumpkey`, `oem partition dump nflasha*`, `oem partition dump nflasha <hex_off> <hex_cnt>`, `upload:<path>`, `reboot`.
- **Rejected**: `download:*`, `flash:*`, `erase:*`, `oem poke*`, `oem peek*`, `oem wdt*`, `boot`, `continue`, and any control-character input.
- Every `upload:<path>` enforces:
  1. **No overwrite**: refuses immediately if `<path>` already exists;
  2. **Exact free-space guard**: checks `statvfs()` on the parent directory against `DATA` `total + 16 MiB` safety margin before writing a single byte;
  3. **Immediate `OKAY` + atomic `.part` cold-readback dual-hash**: streams USB data into `<path>.part.<pid>` (`0600`) while computing wire **SHA-256 + SHA-512**, immediately drains the device's trailing `"OKAY"` / `"FAIL"` packet over USB (so multi-hundred-MiB SD readbacks never trip device-side USB send timeouts), then runs `fsync()` + `posix_fadvise(POSIX_FADV_DONTNEED)` and reads the `.part` file back from storage to verify disk **SHA-256 + SHA-512** match byte-for-byte;
  4. **Commit only when both `OKAY` and readback pass**: atomically commits `.part` -> `<path>` (`link` + `unlink`, with FAT fallback) and `fsync`s the parent directory, emitting `VERIFIED_DUAL_HASH path=... bytes=... sha256=... sha512=... readback=ok`. Any mid-transfer failure, post-`DATA` `FAIL`, space exhaustion, or readback mismatch immediately `unlink()`s `.part`.

### `MODE_WRITE_SLOTS` (Explicit Opt-In Only)
Requires **both** `--allow-write-slots` **and** `--expected-sha256 <64hex>` (non-zero lowercase SHA-256):
- Permits `download:<path>` and `flash:nflasha2` (never any other partition such as `nflasha6` or `nflasha`).
- Enforces `0 < size <= 524288` bytes (512 KiB sparse image limit) and exact SHA-256 match **before** sending any USB bytes.
- Requires a completed `DATA` + `OKAY` transfer in the same process immediately prior to `flash:nflasha2`; approval is single-use and cleared by any intervening command.

### `oem darwin` Watchdog Quiescent Check
Matches the verified quiescent state rules:
- `INFOcounters @200026fc:` must be `ff ff ff ff` (disabled) or stable `00 00 00 00` across repeated samples (single `00 00 00 00` is provisional).
- `INFOreloads  @2000003c:` bytes must each be in `{0x00, 0x0a}` (`{0, 10}`).
- Any active counter, unrecognized reload byte, missing line, or duplicate line fails closed.

## Building

### 1. Host Unit Tests (macOS or Linux)
```bash
make -C c test
```

### 2. Static Cross-Compilation for Milk-V Duo (CV1800B / Duo 256M)
Compiles a standalone static RISC-V binary with zero shared library dependencies using `usb_usbfs.c`:
```bash
# Using zig cc (macOS or Linux):
make -C c clean linux CC="zig cc -target riscv64-linux-musl" LDFLAGS="-static -s"

# Or using Milk-V official Linux toolchain:
CROSS_COMPILE=riscv64-unknown-linux-musl- STATIC=1 make -C c linux
```

### 3. Native Linux Build
```bash
# Zero-dependency usbdevfs backend (default)
make -C c linux

# Optional libusb-1.0 backend (dynamically linked for LGPL-2.1 compliance)
make -C c linux-libusb
```

## Usage on Milk-V Duo

Ensure the Milk-V Duo USB port is switched to USB Host mode (`/opt/r5-duo/bin/duo-usb-host.sh host`, or `reset-host` if `dwc2` port power was previously cycled) and `/dev/bus/usb` is accessible (root or appropriate `udev`/`mdev` rules). By default `camera-payload/build/fastboot.bin` enumerates `18d1:4ee0` on the camera's **side USB Type-C port** (connect carrier `USB1` to camera side Type-C while Duo's onboard Type-C is unplugged; or to Multi front-row USB 2.0 if built with `USB_PORT=multi`).

### Direct Fastboot CLI (`r5_fastboot_cli`)
```bash
# Wait up to 15 s for 18d1:4ee0 and select USB configuration 1
./r5_fastboot_cli --configure-only --wait-ms 15000

# Read-only probe + watchdog quiescent verification
./r5_fastboot_cli --check-darwin -- getvar:version "oem partition"

# Dump Mira/Cetus BootROMs, Cetus OSPI-NOR, eMMC boot0, XTS key, and decrypted nflasha2
./r5_fastboot_cli -- \
  "oem dumpkey" "upload:/mnt/sd/r5-duo/emmc_xts_key.bin" \
  "oem dumpbrom" "upload:/mnt/sd/r5-duo/bootrom.bin" \
  "oem cetus dumpbrom" "upload:/mnt/sd/r5-duo/cetus_bootrom.bin" \
  "oem cetus dumpnor" "upload:/mnt/sd/r5-duo/cetus_ospi_nor.bin" \
  "oem partition dump nflashaB0" "upload:/mnt/sd/r5-duo/emmc_boot0.bin" \
  "oem partition dump nflasha2" "upload:/mnt/sd/r5-duo/nflasha2.bin" \
  reboot
```

### Python Orchestrator (`python/r5_duo_workflow.py`)
```bash
# 1. Offline self-test (allowlist, watchdog parser, config schema, FAT12+BK4 6-slot parser)
python3 python/r5_duo_workflow.py selfcheck

# 2. Safe default read-only backup (UART inject -> USB wait -> dumps -> manifest -> reboot)
cp python/config.example.json /opt/r5-duo/python/config.json
python3 python/r5_duo_workflow.py backup --config /opt/r5-duo/python/config.json

# 3. Offline inspection of decrypted nflasha2.bin (FAT12 + BK4 banks + all 6 FL2/FL3 slots)
python3 python/r5_duo_workflow.py inspect /mnt/sd/r5-duo/backups/<run>/nflasha2.bin
```

The `inspect` subcommand reports BK4 bank integrity (`0x0` and `0xef000`) and all six FL2/FL3 LOOK slot property IDs (`02cf0b69`, `02cf0b6f`, `02cf0b93`, `02cf0b95`, `02cf0b97`, `02cf0b99`) for both `/backup.bin` and `/backup.bak`.
