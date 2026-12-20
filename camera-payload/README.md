# Camera-Side Bare-Metal Fastboot RAM Payload (`camera-payload/`)

> **License Boundary:** This subdirectory is licensed under **`GPL-2.0-only`** (see [LICENSE](LICENSE)) because its standalone bare-metal hardware bring-up follows public Linux kernel device-tree and driver register sequences for CXD90057/CXD90058 (`cxd90057.dtsi`, `usb_ss.dtsi`, `usb_otgcore`, `dwc3-of-cxd`, `cxd-phy`, `elpspacc`, `arasan sdhci`, `sdm2_partition_table.h`, `pm_core.c`). It compiles into an independent AArch64 binary (`build/fastboot.bin`) running exclusively in camera eSRAM and communicates with the MIT-licensed Milk-V Duo host tools strictly over UART and USB Fastboot protocols.

## Directory Layout

```text
camera-payload/
├── LICENSE                 # GPL-2.0-only license
├── Makefile                # AArch64 freestanding build, .cflags.stamp tracker, ELF/FP-NEON/port verifier
├── mira.ld                 # Mira (CXD90057) eSRAM linker script (entry 0xFE020000, <= 64 KiB)
├── include/
│   ├── r5_config.h         # Build-time USB port & Type-C CC polarity config (default: Side Type-C)
│   ├── r5_fw400_abi.h      # ILCE-7RM5 FW 4.00 ABI: entry points, function prototypes & struct offsets
│   ├── r5_hw.h             # CXD90057 MMIO base addresses, GPIO SET/CLR macros, DWC3/SDHCI/SPACC regs
│   └── r5_payload.h        # Internal module interfaces, r5_main entry & linker blob symbols
├── src/
│   ├── entry.S             # AArch64 bare-metal startup (zero BSS, stack setup, jump to r5_main)
│   ├── main.c              # Boot sequence: timer/LED -> Darwin CS -> Cetus -> eMMC -> DWC3 USB -> poll loop
│   ├── soc_basic.c         # 4 MHz timer0, status LED blink/activity helper
│   ├── darwin_sio.c        # Darwin PMIC SPI/SIO chip-select & watchdog counter inspection
│   ├── cetus_link.c        # Mira <-> Cetus SPI IPC & Multi-port 115200 8N1 UART telemetry
│   ├── emmc_sdhci.c        # Arasan SDHCI eMMC read-only driver + EXT_CSD[226] boot0/1 sizing + SDM2 parser
│   ├── crypto_spacc.c      # Runtime eMMC AES-256-XTS key derivation (zero hardcoded keys)
│   ├── usb_dwc3.c          # CXD90057 USB 2.0 HS PHY + TCA + DWC3 gadget + Side Type-C mux/auto-flip
│   └── fastboot_srv.c      # Strictly read-only Fastboot command server (18d1:4ee0)
├── cetus/
│   ├── entry.S             # CXD90058 (Cetus) co-processor startup
│   ├── agent.c             # Cetus SPI/UART proxy + read-only Cadence OSPI-NOR driver (Micron/Macronix)
│   ├── chainload_agent.c   # Optional dual-chip Cetus chainload helper
│   └── cetus.ld            # Cetus SRAM linker script
├── chainload/
│   └── main.c              # Route A pure-RAM cold-boot chainloader & DRAM patch hooks (zero flash writes)
├── opengate/
│   ├── lzss_pack.py        # Host-side LZSS compressor for opengate_raw.bin -> opengate_raw.lzss
│   ├── mira_raw.ld         # Uncompressed stage-2 linker script (linked at 0xFE028000)
│   ├── og_patch.c          # Freestanding AArch64 Linux userspace patcher (tmpfs /tmp_wbshd bind-mount)
│   ├── og_patch.ld         # Minimal ELF linker script (<= 2048 B initrd slot)
│   ├── sfx.ld              # LZSS self-extracting wrapper linker script (entry 0xFE020000)
│   └── sfx_stub.S          # AArch64 LZSS decompressor stub (unpacks to 0xFE028000, cleans I/D cache)
```

## Design Guarantees

1. **Read-Only by Construction**: Implements only diagnostic and read-only backup Fastboot commands (`getvar:*`, `oem help`, `oem darwin`, `oem cetus`, `oem cetus dumpbrom`, `oem cetus dumpnor[:<hex_off>[:<hex_len>]]`, `oem dumpbrom`, `oem dumpkey`, `oem partition`, `oem partition dump <nflasha[N|B0|B1]> [<hex_off> [<hex_cnt>]]`, `upload`, `reboot`). No eMMC or NOR write/flash command exists in this payload.
   - `oem partition dump nflashaB0` / `nflashaB1` automatically uses the exact hardware boot partition size read via `CMD8` `EXT_CSD[226]` (`BOOT_SIZE_MULT`) and rejects out-of-range offsets cleanly before entering `DATA` mode.
   - `oem cetus dumpnor` supports both Micron Xccela (`2C 5B 1A`) and Macronix 1.8V Octal NOR (`C2 80 3A`, `+0x20` capacity encoding) via Cadence OSPI indirect read (`0xF1054000`).
2. **Zero Hardcoded Sony Keys or Firmware**: Contains **no** proprietary Sony firmware and **no** hardcoded AES-XTS keys. When `oem dumpkey` or `oem partition dump nflasha<N>` is requested, `src/crypto_spacc.c` derives the 64-byte AES-256-XTS key dynamically at runtime on the camera itself by reading the camera's own mapped mask BootROM (`0xFFFF6984` + `0xFFFFB800`) and eMMC `boot0` (`EXBL`) loader into eSRAM and wiping intermediate key material immediately after. During Milk-V Duo backup, `oem dumpkey` saves the derived key directly into the backup folder (`emmc_xts_key.bin` + `emmc_xts_key.hex`) on the Duo's SD card alongside `bootrom.bin`, `nflasha2.bin`, and `nflasha2.raw.bin`.
3. **Fits 64 KiB eSRAM (`0xFE020000`) With Zero FP/NEON Instructions**: Compiles with `-Os -mgeneral-regs-only -mstrict-align -Wall -Wextra -Werror` using either `zig cc` (macOS/Linux) or `aarch64-linux-gnu-gcc` (Linux). The `verify` gate automatically checks ELF magic/machine/entry (`0xFE020000`), size (`<= 65536` bytes), zero FP/ASIMD instructions across both `fastboot.elf` and `cetus_agent.elf`, UART banners, and the compiled USB port marker.

## USB Port Routing & Build-Time Configuration

Sony A7R V (`ILCE-7RM5` / `CXD90057`) has a single DWC3 USB controller (`0xF10C0000`) routed behind a hardware USB 2.0 `D+/D-` switch and a Type-C CC1/CC2 polarity flip mux (both live-verified on real A7R V hardware):

| Option (`include/r5_config.h` / `make`) | Default | Hardware Routing & Behavior |
|---|---|---|
| `R5_USB_PORT_TYPEC=1` (`USB_PORT=typec` or default) | **Default** | Switches Mira `GPIO Port 17 (0xF102E000) Bit 16 = 1` (side USB Type-C) and `GPIO Port 13 (0xF102A000) Bit 1` (CC1/CC2 `D+/D-` polarity mux). Fastboot (`18d1:4ee0`) enumerates on the **camera's side USB Type-C port** at 480 Mbps High-Speed; Multi only needs the 4 UART wires. |
| `R5_USB_TYPEC_AUTO_FLIP=1` (`TYPEC_CC=auto`) | **Default** | If no USB host reset/connect is seen within `R5_USB_TYPEC_FLIP_MS` (`1500 ms`), cleanly drops `DCTL.RUN_STOP`, drains stale events, toggles CC1 ↔ CC2, logs `usb typec cc1`/`cc2`, and reconnects — both Type-C plug orientations work automatically. |
| `TYPEC_CC=cc1` / `TYPEC_CC=cc2` | Optional | Locks initial polarity (`R5_USB_TYPEC_CC_INIT=0u` or `1u`) and disables auto-flip (`R5_USB_TYPEC_AUTO_FLIP=0`). |
| `R5_USB_PORT_TYPEC=0` (`USB_PORT=multi`) | Optional | Keeps cold-reset default (`GPIO(17,16) = 0`), routing Fastboot (`18d1:4ee0`) to the **Multi 15-pin front-row USB 2.0 pins (`A1=5V, A2=D-, A3=D+, A5=GND`)**. All Type-C mux code is compiled out (`~23.7 KiB`). |

All macro bounds (`GPIO port <= 22`, `bit < 32`, `100 ms <= R5_USB_TYPEC_FLIP_MS <= 60000 ms`) are enforced at compile time via `_Static_assert`.

## Build

`camera-payload/Makefile` tracks `ACTIVE_TC|USB_PORT|TYPEC_CC|CFLAGS` via `build/.cflags.stamp`, so switching options incrementally automatically rebuilds all affected objects without needing `make clean`.

```sh
# 1. Default build: Camera side USB Type-C with CC1/CC2 auto-flip (~24.3 KiB)
make -C camera-payload
# (or from repository root: make build-fastboot)

# 2. Optional: lock Type-C CC orientation (cc1 or cc2)
make -C camera-payload TYPEC_CC=cc1

# 3. Optional: route Fastboot back to Multi 15-pin front-row USB 2.0 (~23.7 KiB)
make -C camera-payload USB_PORT=multi
# (or from repository root: make build-fastboot USB_PORT=multi)

# 4. Pure-RAM cold-boot chainloader (zero flash writes, ~3.6 KiB)
make -C camera-payload chainload
# (or from repository root: make build-chainload)

# 5. Pure-RAM 3:2 Open Gate chainloader (Route A, LZSS self-extracting, zero flash writes, ~6.9 KiB)
make -C camera-payload opengate
# (or from repository root: make build-opengate)

# Output binaries (entry 0xFE020000, <= 64 KiB; opengate_mvp1.bin <= 7200 B Cetus SPI budget):
#   camera-payload/build/fastboot.bin
#   camera-payload/build/chainload.bin
#   camera-payload/build/opengate_mvp1.bin
```

## Route A Pure-RAM 3:2 Open Gate (`opengate_mvp1.bin`)

`build/opengate_mvp1.bin` (`7060 B` LZSS SFX `<= 7200 B` unpacking `8928 B` to `0xFE028000` so UART injection finishes well inside Cetus's `3.0 s` `SPI 1st` boot window, zero writes to eMMC or OSPI-NOR, strictly RAM-only — power-cycling the camera restores 100% stock firmware) enables native 3:2 aspect-ratio recording (both normal Movie and S&Q 4K 10-bit), full-screen 3:2 LiveView/AF, and in-camera playback on **Sony A7R V (`ILCE-7RM5`, FW 4.00)** across all 10-bit 4K and 8K modes while keeping 8-bit 4K, HD, and Still/Photo modes 100% stock:

| Camera Video Mode | Bit Depth / Codec | Output Resolution & Aspect | Notes |
|---|---|---|---|
| **XAVC HS 8K** (24p / 25p, 200M / 400M) | 10-bit 4:2:0 HEVC | **`6144 × 4096` (3:2)** | Dual-core IMOLA encode & decode (`Vsize_Core0 = 2048`), 256px aligned, H.265 L6.0 / L6.1 (live-verified `6144×4096`, 447 Mbps) |
| **XAVC HS 4K** (Movie & S&Q, 24/25/30/50/60p, 4:2:0 & 4:2:2) | 10-bit HEVC | **`3072 × 2048` (3:2)** | Single-core Movie + dual-core S&Q (`Vsize_Core0 = 1024`), 256px aligned, H.265 L5.0 / L5.1 (live-verified 24p/60p 4:2:0 & 4:2:2 & S&Q) |
| **XAVC S 4K** (Movie & S&Q, 4:2:2 10-bit, 24/25/30/50/60p) | 10-bit 4:2:2 AVC | **`3072 × 2048` (3:2)** | Long-GOP H.264 (S&Q `Vsize_Core0 = 1024`), `avcC` Level 5.1 / 5.2 (live-verified 24p/60p) |
| **XAVC S-I 4K** (Movie & S&Q, 4:2:2 10-bit, 24/25/30/50/60p) | 10-bit 4:2:2 All-Intra AVC | **`3072 × 2048` (3:2)** | Dual-core AVC (`Vsize_Core0 = 1024`), Level 5.1 / 5.2 (live-verified 60p 621 Mbps, seamless split) |
| **XAVC S 4K** (4:2:0 8-bit) / **XAVC S HD** / **Still** | 8-bit / Photo | **100% Stock** (`3840×2160` / `1920×1080` / Still) | Unmodified recording, LiveView, and playback (all live-verified) |

> **Known Scope Notes (MVP-1)**:
> - **Sensor readout crop**: MVP-1 keeps Sony's native 16:9 Movie sensor `drive_mode`s (`0x08c0` 2×2 `4752×2672`, `0x0820` `3840×2160`, `0x02c0` `7680×4320`), so the inner 3:2 crop is `1.19×` in FF 4K 24p/30p and `1.47×` in 4K 60p / 8K 24p (verified from Sony RTMD `0xe40a`). Sidecar `CxxxxM01.XML` keeps stock dimension text while the MP4 container (`tkhd`/`stsd`) and HEVC/AVC SPS carry exact `6144×4096` / `3072×2048` 1:1 SAR.
> - **4K USB Streaming (UVC)**: `appFw.so` reuses the saved Movie `yuvbit` when entering 4K 8-bit USB Streaming. Switch Movie file format to 8-bit `XAVC S 4K` (or power-cycle to stock) before using 4K USB Streaming.

### Pure-RAM Patch Pipeline (All Pre-Image Checked; ABI Recorded in [r5_fw400_abi.h](include/r5_fw400_abi.h))
1. **Cetus `cpapp-b.bin` (via Mira PCIe Pre-`KRNE` hook `0xFE04F474`)**: Places a **63-word (`252 B`)** zero-veneer Thumb-2 cave at verified zero-padded `.text` `VA 0x00BEF168` (`file off 0x00AE7168`) with **5 hooks** (`10` pre-image-checked `u32` word patches: `cave_smf`, `cave_wf_chk`, `cave_rc2`, `cave_rc2b`, `cave_idt`).
   - **Open Gate active condition**: `(mov_size == 1) || (mov_size == 3 && yuvbit == 0)`, where `yuvbit` (`SET_MOVIE_FORMAT` `r6[18]` -> `@0x0157AA6C`) is **`0 = 10-bit`** (all 8K/4K 10-bit formats: `XAVC HS 8K`, `XAVC HS 4K` 4:2:0/4:2:2, `XAVC S 4K` 4:2:2 10-bit, `XAVC S-I 4K`) and **`1 = 8-bit`** (`XAVC S 4K` 4:2:0 8-bit, which restores stock `3840×2160` in RAM `main_table` `0x01915B30`).
   - **Movie-mode LiveView / Aspect gate**: Uses Sony's native `[ParamSet + 0x1c] == 0` predicate (`0 = Movie`, `1/2 = Still`) and `[ParamSet + 0x7c] = mov_size`, plus 100% stock native Movie sensor `drive_mode`s (`0x08C0`/`0x0880`/`0x0820`/`0x02C0`/`0x0280`). `cave_idt` (`0x004A1B3E`) sets `[ImageParam + 0x458] = 2` (3:2), `cave_wf_chk` (`0x004B53E2`) aligns `WF::CheckAspectValid` (`0x004B53E0`) with `ParamSet_vd + 0x1c == 0 && is_og` so all 9 `WF` readout/LiveView/REC callers pass cleanly, and `[ImageParam + 0x458] = 2` feeds both IDT/AF (`640×428`) and `SyncYCOut::SetPinConfig` (`[r4, #0x50] = 2 -> Pin.aspect = 1 -> VDF::set_vph_aspect_info = 2`) for native full-screen 3:2 LCD (`640×480`) and EVF (`640×428`).
2. **Mira RTOS `av-cam.bin` (in Mira DRAM `0x401000000` at Pre-Kernel hook `0xFE04EB00`)**: Applies **70** pre-image-checked `u32` patches (clip table `0x38ADD8`, AVC size table `0x353F50[0]`, DFS clock tiers `0x16A4B0`/`0x178FE0`, 4K IMOLA queue doubling `0x1A2D5C`, AVC SEI stuffing `0x279A20`, plus full in-camera playback decode path: `sfmc_dec_timing_ext_isp`, `ImolaDecStart`, `sfmc_dec_output_video`, `imola_dec_state`, and `get_aspect_ratio`) and **116** encoder slot pairs (`75` normal Movie + `41` S&Q: `30` HEVC 4K normal + `30` HEVC 4K S&Q + `8` HEVC 8K + `21` AVC 4K 4:2:2 10-bit normal + `27` AVC S-I 4K / S&Q 4:2:2 10-bit).
3. **Linux Userspace `libmpr.so` (via `INITRD.IMG` + `og_patch.elf` `1460 B <= 2048 B` in `/tmp_wbshd` `tmpfs` + `MS_BIND`)**: Applies **41** pre-image-checked `u32` patches (`g_videoParamComb` `VPC[2/4/5/7/9]`, `ConvWriterParam` preserving `VPC[0]` 8-bit 4K at `3840×2160`, `GetLevelIdc`, `ConvertSizeToResolutionEnum`, `BuildVideoStsd`, `GetVprfProfile` preserving both stock `3840`/`7680` and 3:2 `3072`/`6144` clips for `avc1` & `hvc1`, `GetVprfSar`, and `XavcsMovieReader`).

### Milk-V Duo Quick Upload & Test Command
Upload `camera-payload/build/opengate_mvp1.bin` from your host to `/mnt/sd/r5-duo/opengate_mvp1.bin` on the Milk-V Duo:
```sh
ssh root@192.168.42.1 'cat > /mnt/sd/r5-duo/opengate_mvp1.bin && sha256sum /mnt/sd/r5-duo/opengate_mvp1.bin' < camera-payload/build/opengate_mvp1.bin
```
Then run on the Milk-V Duo (stops the background service, loads `UNLOCK_CODE`, and injects within Cetus's `SPI 1st` window using `--transmit-start-ms 700 --record-gap-ms 5`):
```sh
/etc/init.d/S99z-r5-duo-bridge stop; killall -9 r5-duo-runner.sh duo_uart_boot 2>/dev/null || true; . /etc/r5-duo.conf; [ -f /mnt/sd/r5-duo/r5-duo.conf ] && . /mnt/sd/r5-duo/r5-duo.conf; /opt/r5-duo/bin/duo_uart_boot inject --uart /dev/ttyS2 --reset-gpio 375 --multi-en-gpio 373 --unlock-code "$UNLOCK_CODE" --transmit-start-ms 700 --record-gap-ms 5 --ready-timeout-ms 500 --payload /mnt/sd/r5-duo/opengate_mvp1.bin
```

## Expected Multi-Port UART Boot Log (`115200 8N1`)

After `duo_uart_boot inject` streams `fastboot.bin` at `48000 8O1` and switches to `115200 8N1`:

```text
[cetus] hello uart!
[mira] cetus agent up
[mira] emmc ready
[mira] usb port typec        # present in default Type-C build (omitted in USB_PORT=multi)
[mira] fastboot ready
[mira] usb typec cc2         # logged automatically after 1.5 s if the Type-C plug is inserted flipped
```
