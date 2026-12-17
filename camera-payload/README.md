# Camera-Side Bare-Metal Fastboot RAM Payload (`camera-payload/`)

> **License Boundary:** This subdirectory is licensed under **`GPL-2.0-only`** (see [LICENSE](LICENSE)) because its standalone bare-metal hardware bring-up follows public Linux kernel device-tree and driver register sequences for CXD90057/CXD90058 (`cxd90057.dtsi`, `dwc3-of-cxd`, `cxd-phy`, `elpspacc`, `arasan sdhci`). It compiles into an independent AArch64 binary (`build/fastboot.bin`) running exclusively in camera eSRAM and communicates with the MIT-licensed Milk-V Duo host tools strictly over UART and USB Fastboot protocols.

## Design Guarantees

1. **Read-Only by Construction**: Implements only diagnostic and read-only backup Fastboot commands (`getvar:*`, `oem help`, `oem darwin`, `oem cetus`, `oem dumpbrom`, `oem dumpkey`, `oem partition`, `oem partition dump ...`, `upload`, `reboot`). No eMMC write/flash command exists in this payload.
2. **Zero Hardcoded Sony Keys or Firmware**: Contains **no** proprietary Sony firmware and **no** hardcoded AES-XTS keys. When `oem dumpkey` or `oem partition dump nflasha<N>` is requested, `src/crypto_spacc.c` derives the 64-byte AES-256-XTS key dynamically at runtime on the camera itself by reading the camera's own mapped mask BootROM (`0xFFFF6984` + `0xFFFFB800`) and eMMC `boot0` (`EXBL`) loader into eSRAM and wiping intermediate key material immediately after. During Milk-V Duo backup, `oem dumpkey` saves the derived key directly into the backup folder (`emmc_xts_key.bin` + `emmc_xts_key.hex`) on the Duo's SD card alongside `bootrom.bin` and `nflasha2.bin`.
3. **Fits 64 KiB eSRAM (`0xFE020000`)**: Compiles cleanly with `-Os -mgeneral-regs-only -mstrict-align` using either `zig cc` (macOS/Linux) or `aarch64-linux-gnu-gcc` (Linux).

## Build

```sh
# Auto-detects zig (macOS/Linux) or aarch64-linux-gnu-gcc (Linux)
make -C camera-payload

# Output binary (~11-15 KiB, entry 0xFE020000):
#   camera-payload/build/fastboot.bin
```
