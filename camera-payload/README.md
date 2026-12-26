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
│   ├── main.c              # Route A pure-RAM cold-boot chainloader, Plan A C01 & MVP-1 DRAM hooks
│   ├── regmatrix_probe.c   # Standalone pure-RAM RegMatrix col=11 sensor mode probe (P=5/6/7, zero Backup writes)
│   ├── winwv_probe.c       # Standalone pure-RAM RegMatrix col=11 (0x45) fixed-height vertical window shift probes
│   ├── planb_p2_probe.c    # Standalone pure-RAM Plan B Phase-2 PDAF-sync & 2800/3168 vertical expansion probes
│   └── reset_bc0015.c      # Standalone single-purpose 0x00BC0015/0x00BC001C Backup recovery payload (isolated)
├── opengate/
│   ├── lzma_pack.py        # Clean-room host ARM64 B/BL BCJ + LZMA1 packer + verifier (lc=0,lp=2,pb=2,dict=16384)
│   ├── lzss_pack.py        # Legacy host LZSS packer (retained for reference)
│   ├── mira_raw.ld         # Uncompressed stage-2 linker script (linked at 0xFE028000)
│   ├── og_patch.c          # Freestanding AArch64 Linux userspace patcher (tmpfs /tmp_wbshd bind-mount)
│   ├── og_patch.ld         # Minimal ELF linker script (1336 B <= 2048 B initrd slot)
│   ├── sfx.ld              # ARM64 BCJ + LZMA1 self-extracting wrapper linker script (entry 0xFE020000)
│   ├── sfx_lzma.c          # Bare-metal LZMA1 (lc=0,lp=2,pb=2) decompressor + host test harness (sfx_lzma_host)
│   └── sfx_stub.S          # AArch64 EL3 BCJ+LZMA1 SFX stub (0xFE110000 stack, unpacks to 0xFE028000, reverse BCJ & cache clean)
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

# 4. Pure-RAM cold-boot chainloader (zero flash writes, ~3.3 KiB)
make -C camera-payload chainload
# (or from repository root: make build-chainload)

# 5. Pure-RAM 3:2 Open Gate chainloader (Route A, ARM64 BCJ + LZMA1 SFX, zero flash writes, 7188 B <= 7200 B)
make -C camera-payload opengate
# (or from repository root: make build-opengate)

# 6. Standalone Pure-RAM RegMatrix col=11 Sensor Mode Probes (P=5/6/7: 0x46/0x44/0x43, 3740 B each <= 7200 B, zero Backup NVRAM writes)
make -C camera-payload regmatrix-probe

# 7. Standalone Pure-RAM RegMatrix col=11 (0x45) Fixed-Height Vertical Window Shift Probes (5 binaries, 3752/3776 B <= 7200 B, zero Backup NVRAM writes)
make -C camera-payload winwv-probe

# 8. Standalone Pure-RAM Plan B Phase-2/2b PDAF-Sync, Height-Expansion & Full-Sensor Squash Probes (6 binaries: 3872..4772 B <= 7200 B, zero Backup NVRAM writes)
make -C camera-payload planb-p2-probe

# Output binaries (entry 0xFE020000, <= 64 KiB; Open Gate / probe payloads <= 7200 B Cetus SPI budget):
#   camera-payload/build/fastboot.bin                 (~24.3 KiB Type-C / ~23.7 KiB Multi, 0 FP/NEON)
#   camera-payload/build/chainload.bin                (3348 B, 0 FP/NEON)
#   camera-payload/build/opengate_mvp1.bin            (7188 B ARM64-BCJ+LZMA1 SFX <= 7200 B, raw 10076 B @ 0xFE028000, og_patch.elf 1336 B <= 2048 B, 0 FP/NEON, host sfx_lzma_host round-trip verified)
#   camera-payload/build/regmatrix_probe_p5_46.bin    (3740 B uncompressed <= 7200 B, 0 FP/NEON, Reg 0x0001 = 0x46)
#   camera-payload/build/regmatrix_probe_p6_44.bin    (3740 B uncompressed <= 7200 B, 0 FP/NEON, Reg 0x0001 = 0x44)
#   camera-payload/build/regmatrix_probe_p7_43.bin    (3740 B uncompressed <= 7200 B, 0 FP/NEON, Reg 0x0001 = 0x43)
#   camera-payload/build/winwv_probe_p1_center.bin    (3752 B uncompressed <= 7200 B, 0 FP/NEON, 0x45 ST=0x0239 SZ=0x0543 r05=0x05)
#   camera-payload/build/winwv_probe_p2a_top_zaf.bin  (3752 B uncompressed <= 7200 B, 0 FP/NEON, 0x45 ST=0x0049 SZ=0x0543 r05=0x05)
#   camera-payload/build/winwv_probe_p2b_top_nozaf.bin(3776 B uncompressed <= 7200 B, 0 FP/NEON, 0x45 ST=0x0049 SZ=0x0543 r05=0x01)
#   camera-payload/build/winwv_probe_p3a_bot_zaf.bin  (3752 B uncompressed <= 7200 B, 0 FP/NEON, 0x45 ST=0x0429 SZ=0x0543 r05=0x05)
#   camera-payload/build/winwv_probe_p3b_bot_nozaf.bin(3776 B uncompressed <= 7200 B, 0 FP/NEON, 0x45 ST=0x0429 SZ=0x0543 r05=0x01)
#   camera-payload/build/planb_p2_pdaf.bin            (3872 B uncompressed <= 7200 B, 0 FP/NEON, 0x45 ST=0x0049 SZ=0x0543 PDAF/DEFDET/Table E sync)
#   camera-payload/build/planb_p2_h2800.bin           (4724 B uncompressed <= 7200 B, 0 FP/NEON, 0x45 ST=0x01B9 SZ=0x0583 ActiveH=2800 + ScTable)
#   camera-payload/build/planb_p2_h3168.bin           (4724 B uncompressed <= 7200 B, 0 FP/NEON, 0x45 ST=0x0049 SZ=0x063B ActiveH=3168 + ScTable)
#   camera-payload/build/planb_p2b_h2800.bin          (4736 B uncompressed <= 7200 B, 0 FP/NEON, ActiveH=2800 + full-sensor SyncRC squash)
#   camera-payload/build/planb_p2b_h3168.bin          (4736 B uncompressed <= 7200 B, 0 FP/NEON, ActiveH=3168 + full-sensor SyncRC squash)
#   camera-payload/build/planb_p2b_h3168_r19_2d.bin   (4772 B uncompressed <= 7200 B, 0 FP/NEON, ActiveH=3168 + squash + Reg 0x0019 = 0x2D)
#   camera-payload/build/planb_p2c_h3168.bin          (4772 B uncompressed <= 7200 B, 0 FP/NEON, ActiveH=3168 + Rect1+Rect2 + LDC 3168, LIVE PASS)
```

## Route A Pure-RAM 3:2 Open Gate (`opengate_mvp1.bin`)

`build/opengate_mvp1.bin` (`7188 B` AArch64 B/BL BCJ + LZMA1 `lc=0, lp=2, pb=2, dict=16384` SFX `<= 7200 B`, SHA-256 `b715d491...`, unpacking `10076 B` to `0xFE028000` using USBDMA `0xFE100000` for `4246`-prob `8492 B` probability state and `0xFE110000` stack, verified via `sfx_lzma_host` round-trip check, `0` FP/NEON instructions) finishes UART injection well inside Cetus's `3.0 s` `SPI 1st` boot window with zero writes to eMMC or OSPI-NOR (power-cycling restores 100% stock firmware). It enables native 3:2 aspect-ratio recording (Movie and S&Q 4K 10-bit), full-screen 3:2 LiveView/AF, and in-camera playback on **Sony A7R V (`ILCE-7RM5`, FW 4.00)** across all 4K (unified 8-bit & 10-bit) and 8K modes while keeping HD and Still/Photo modes 100% stock:

| Camera Video Mode | Bit Depth / Codec | Output Resolution & Aspect | Notes |
|---|---|---|---|
| **XAVC HS 8K** (24p / 25p, 200M / 400M) | 10-bit 4:2:0 HEVC | **`6144 × 4096` (3:2)** | Dual-core IMOLA encode & decode (`Vsize_Core0 = 2048`), 256px aligned, H.265 L6.0 / L6.1 (live-verified `6144×4096`, 447 Mbps) |
| **XAVC HS 4K** (Movie & S&Q, 24/25/30/50/60p, 4:2:0 & 4:2:2) | 10-bit HEVC | **`3072 × 2048` (3:2)** | Single-core Movie + dual-core S&Q (`Vsize_Core0 = 1024`), 256px aligned, H.265 L5.0 / L5.1 (live-verified 24p/60p 4:2:0 & 4:2:2 & S&Q) |
| **XAVC S 4K** (Movie & S&Q, 4:2:2 10-bit & 4:2:0 8-bit, 24/25/30/50/60p) | 10-bit / 8-bit AVC | **`3072 × 2048` (3:2)** | Unified 4K Open Gate (Long-GOP H.264, S&Q `Vsize_Core0 = 1024`, `avcC` Level 5.1 / 5.2) |
| **XAVC S-I 4K** (Movie & S&Q, 4:2:2 10-bit, 24/25/30/50/60p) | 10-bit 4:2:2 All-Intra AVC | **`3072 × 2048` (3:2)** | Dual-core AVC (`Vsize_Core0 = 1024`), Level 5.1 / 5.2 (live-verified 60p 621 Mbps, seamless split) |
| **XAVC S HD** / **Still** | 1080p / Photo | **100% Stock** (`1920×1080` / Still) | Unmodified recording, LiveView, and playback (all live-verified) |

> **Scope Notes & Known Boundaries**:
> - **M1 Unified Plan A (`C01` `0x49` Full-Frame 3:2 in all 4K 24p–60p modes)**: Redirects all 4K Movie modes (`idx=21/23/24`: `0x0820`/`0x0880`/`0x08C0`, unified 8-bit & 10-bit) to **unmodified stock `RegMatrix col=1`** (`Reg 0x0001 = 0x49`, native 11-bit `0x010B`, full 33-block `3168×2112` readout; `0` bytes modified inside `RegMatrix` body; `TC[4]` kept at stock `1000 = 0x03E8`) with `.rodata` descriptor + dual ZAF cave `0x00C23EB0..0x00C25B00` (V-OB lines `142..149`, image `154..2269`, `GetZafTable` `_z0/_nz` dispatch), dual-pipe DPC crop/DDX LUT fix (`crop_x=54 / x0_q=14 / x1_q=324`), **pure-RAM Static DPC** (read-only `Slot 0` lookup of `DEFDET` + `0x02B1` learned hot-pixel tables -> runtime `1×1 -> 3×3` `ConvThin(rm=18)` unpack/convert/pack directly into non-persistent hardware DDX SRAM `76 KB × 2`, zero writes to Backup shadow `0x01E50710..0x01EC9950`), and **Dynamic DPC** (`3×3 curve 2`) — live-verified on real A7R V hardware (hot pixels completely eliminated, full-frame 3:2 normal across all modes).
> - **4K USB Streaming (UVC)**: Because Unified M1 converts **all** 4K modes (including 8-bit `XAVC S 4K`) to `3072×2048` 3:2 while resident in RAM, **4K (`2160p`) USB Streaming (UVC)** is rejected by `av-cam.bin`'s 16:9 32-px alignment check and is unavailable while M1 is active. **`1080p` / `720p` UVC works normally**, and a **cold reboot back to stock firmware immediately restores 4K UVC**.
> - **Proxy Sub-Stream & Aspect Markers (Known Boundaries)**: Proxy sub-streams remain 16:9; verify framing before shooting when in-camera Aspect Markers are enabled.

### Pure-RAM Patch Pipeline (All Pre-Image Checked; ABI Recorded in [r5_fw400_abi.h](include/r5_fw400_abi.h))
1. **Cetus `cpapp-b.bin` (via Mira PCIe Pre-`KRNE` hook `0xFE04F474`)**: Places **133 words** (`532 B`, `0x00BEF168..0x00BEF37C`) in verified zero-padded `.text` and applies **49 delta-word runs / 135 `u32` words** (`CPAPP_MVP1_PRE_FNV1A = 0xAC61447Fu`, all VAs `<= 0x01102DCC`, far below `0x0119E040..0x0119E33F` and `0x01E50710..0x01EC9950` Backup shadows):
   - **Aspect / LiveView hooks (`cave_smf`, `cave_wf_chk`, `cave_rc2`, `cave_rc2b`, `cave_idt`)**: Uses Sony's native `[ParamSet + 0x1c] == 0` Movie gate to update RAM `main_table` (`0x01915B30`: `6144×4096` for 8K, `3072×2048` for 4K) and set `[ImageParam + 0x458] = 2` (3:2) so `WF::CheckAspectValid`, IDT/AF (`640×428`), and `SyncYCOut::SetPinConfig` deliver full-screen 3:2 LCD (`640×480`) and EVF (`640×428`).
   - **Unified In-Place Plan A (`C01` `0x49`) + Pure-RAM Static/Dynamic DPC**: Keeps `GetInfo` (`0x0820`/`0x0880`/`0x08C0`), `ImgModeDefaultParam` (`num_engine=3`, 2-stripe), `RegMatrix` body, Table `+68` `TC[4]=1000`, 8K, HD, and Still/LiveView 100% intact. Hooks `0x002665DC` (`cave_2665dc`) and `0x00266C20` (`cave_266c20`) to return `.rodata` cave descriptors `0x00C23EB0`/`0x00C24A68` (`3072×2112` Camcore dual-stripe crop `[64..3143]`, V-OB `142..149`) and `[r0, #0x0A]`-dispatched `zaf_c01_z0`/`zaf_c01_nz` (`0x00C25620`/`0x00C25890`), hooks `0x00380E3E` (Dynamic DPC `3×3 curve 2`), `0x00353FDC` (`DEFDET`/`0x02B1` read-only `Slot 0` lookup), and `0x0089CA12` (dual-locked `bit23==0 && width==0` runtime `1×1 -> 3×3` `ConvThin(rm=18)` unpack/convert/pack directly into hardware DDX SRAM `0xFF08A000`/`0xFF0BA000` `76 KB × 2`), patches `ImagerDrvParam` `idx=21/23/24` + dual-pipe DPC tables (`0x00D5840C` / `0x00DB3770`) in-place, and points `0x01102DC0/C8/CC` to unmodified stock `RegMatrix col=1` (`Reg 0x0001 = 0x49`, native 11-bit `0x010B`, full 33-block `2112`-line readout).
2. **Mira RTOS `av-cam.bin` (in Mira DRAM `0x401000000` at Pre-Kernel hook `0xFE04EB00`)**: Applies **77** pre-image-checked `u32` patches (34 delta-word runs, `AVCAM_U32_PRE_FNV1A = 0x16C1E390u`: clip table `0x38ADD8`, AVC size tables `0x353F50`/`0x353FD0`, DFS clock tiers `0x16A4B0`/`0x178FE0`, 4K IMOLA queue doubling `0x1A2D5C`, AVC SEI stuffing `0x279A20`, plus full in-camera playback decode path) and **207** encoder slot pairs (185 4K + 22 8K).
3. **Linux Userspace `libmpr.so` (via `INITRD.IMG` + `og_patch.elf` `1336 B <= 2048 B` in `/tmp_wbshd` `tmpfs` + `MS_BIND`)**: Applies pre-image-checked `u32` patches (`g_videoParamComb`, `ConvWriterParam`, `GetLevelIdc`, `ConvertSizeToResolutionEnum`, `BuildVideoStsd`, `GetVprfProfile`, `GetVprfSar`, and `XavcsMovieReader`).

### Pure-RAM RegMatrix `col=11` Sensor Mode Probe (`regmatrix_probe_p5_46` / `p6_44` / `p7_43`)
> **Deprecation Notice (P0 Safety Gate)**: The legacy `opengate_probe.bin` / `planb_probe.c` probe (which wrote to `0x0119E240..0x0119E2BF`, the `BACKUP.BIN` subsystem `0xbc` item `0x00BC0015` NVRAM shadow buffer) has been **permanently removed** and all prior `P=1..7` live observations are **invalidated** due to NVRAM contamination (subsequently restored 100% byte-for-byte via the isolated `make -C camera-payload reset-bc0015` payload; see [../docs/INCIDENT_ROUTE_A_BC0015.md](../docs/INCIDENT_ROUTE_A_BC0015.md)).

To cleanly re-test IMX451 readout mode codes `0x46` (`P5`), `0x44` (`P6`), and `0x43` (`P7`) in pure RAM with **zero Backup NVRAM access**, `make -C camera-payload regmatrix-probe` builds three standalone uncompressed binaries (`3740 B <= 7200 B` each, `0` FP/NEON, no Open Gate / `av-cam` / `initrd` / `og_patch` / LZMA, no `0xFE04EB00` hook, no code cave, and no modification to `0x0095CCFC`):
- `build/regmatrix_probe_p5_46.bin` (`Reg 0x0001 = 0x46`)
- `build/regmatrix_probe_p6_44.bin` (`Reg 0x0001 = 0x44`)
- `build/regmatrix_probe_p7_43.bin` (`Reg 0x0001 = 0x43`)

Each binary applies exactly **5 pre-image-checked `u32` patches** in Cetus `cpapp-b.bin` DRAM:
1. `0x00381144` (`+0x00279144`): `0xF77FF1DC -> 0xBF00E014` (`b.n 0x00381170; nop`) — bypasses the SLVS-EC error `0x0095E046` Backup flush and `ElectrostaticError` crash so non-viable modes remain safely observable without touching flash.
2. `0x011024C0` / `0x011024F0` / `0x01102568` / `0x01102580`: in-place `.rodata` `RegMatrix col=11` updates (`Reg 0x0001 = PROBE_REG0001`, `0x0005 = 0x00`, `0x000E = 0x00`, `0x0010 = 0x00`).

Full clean post-recovery hardware re-test results (`P=5/6/7` non-viable, normal reboot restores 100% stock), the hardware-proven **`make -C camera-payload winwv-probe`** 5-binary `0x45` fixed-height vertical window shift suite (`chainload/winwv_probe.c`), and the follow-up **`make -C camera-payload planb-p2-probe`** 7-binary Phase-2/2b/2c PDAF-sync, vertical expansion, full-sensor squash & LDC-3168 suite (`chainload/planb_p2_probe.c`: `planb_p2_{pdaf,h2800,h3168}` + `planb_p2b_{h2800,h3168,h3168_r19_2d}` + live-verified `planb_p2c_h3168`, keeping `Reg 0x0001 = 0x45` untouched with zero Backup NVRAM writes, zero code caves, and zero `0xFE04EB00` hooks) are documented in [../docs/PLAN_B_PROBE_FEASIBILITY.md](../docs/PLAN_B_PROBE_FEASIBILITY.md).

### Empirical `CxxxxM01.XML` Investigation Conclusion (Milestone 3b)
Binary inspection of FW 4.00 `appFw.so`, `/usr/lib/libmpr.so`, and live-recorded sidecar XML clips (`C0162M01.XML`..`C0173M01.XML`, e.g. `C0163M01.XML`) established why `CxxxxM01.XML` intentionally retains stock values:
- `appFw.so` contains `0` XML / `NrtMeta` symbols; all sidecar `CxxxxM01.XML` generation resides in `/usr/lib/libmpr.so`.
- `XavcsMovieWriter::ConvertVPCToLevel` (`0x117388`) -> `NrtMeta` (`0x2456AC` / `0x24E1AC` / `0x2503DC` / `std::map 0x3BB220`) and `TransAspectRatio2String` (`0x187E88` enum: `"4:3"`, `"16:9"`, `"1:1"`, `"256:135"`, `"512:389"`, `"mixed"` — **no `"3:2"`**) strictly enforce `nonRealTimeMeta:ver.2.20` XSD enums.
- Global `.rodata` string edits (`0x2D6380` `"3840"`, `0x2D6485` `"3840_2160"`, `0x2D64B6` `"16:9"`) corrupt 8-bit 4K/1080p/8K XML and break `GetResolutionFromVideoCodecType` (`0x185270`) playback and Sony Catalyst parsing.
- Conditional `.text` cave patching inside `libmpr.so` is unsafe (risking `0x24E1AC` static `std::map` initialization) and exceeds the tight `7188 / 7200 B` SPI window budget.
- Consequently, `og_patch.c` intentionally leaves `NrtMeta` unmodified — retaining nominal `3840×2160` / `7680×4320` in `CxxxxM01.XML` so `NrtMeta` XSD validation and Log-mode `.cube` LUT embedding continue to work cleanly — while the `.MP4` container (`tkhd`/`stsd`/`hvcC`/`avcC` SPS) remains the authoritative `3072×2048` / `6144×4096` `3:2` `SAR=1:1` source (live-verified across `C0162`..`C0173`).

### Milk-V Duo Quick Upload & Test Command
Upload `camera-payload/build/opengate_mvp1.bin` from your host to `/mnt/sd/r5-duo/opengate_mvp1.bin` on the Milk-V Duo:
```sh
ssh root@192.168.42.1 'cat > /mnt/sd/r5-duo/opengate_mvp1.bin && sha256sum /mnt/sd/r5-duo/opengate_mvp1.bin' < camera-payload/build/opengate_mvp1.bin
```
Then run on the Milk-V Duo (stops the background service, loads `UNLOCK_CODE`, and injects within Cetus's `SPI 1st` window using `--transmit-start-ms 700 --record-gap-ms 5 --no-wait-ready --log-out /tmp/og_m1.log`):
```sh
/etc/init.d/S99z-r5-duo-bridge stop; killall -9 r5-duo-runner.sh duo_uart_boot 2>/dev/null || true; . /etc/r5-duo.conf; [ -f /mnt/sd/r5-duo/r5-duo.conf ] && . /mnt/sd/r5-duo/r5-duo.conf; [ -f /boot/r5-duo/r5-duo.conf ] && . /boot/r5-duo/r5-duo.conf; /opt/r5-duo/bin/duo_uart_boot inject --uart /dev/ttyS2 --reset-gpio 375 --multi-en-gpio 373 --unlock-code "$UNLOCK_CODE" --transmit-start-ms 700 --record-gap-ms 5 --ready-timeout-ms 500 --no-wait-ready --log-out /tmp/og_m1.log --payload /mnt/sd/r5-duo/opengate_mvp1.bin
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
