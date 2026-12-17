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
│   ├── r5_hw.h             # CXD90057 MMIO base addresses, GPIO SET/CLR macros, DWC3/SDHCI/SPACC regs
│   └── r5_payload.h        # Internal module interfaces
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
└── cetus/
    ├── entry.S             # CXD90058 (Cetus) co-processor startup
    ├── agent.c             # Cetus SPI/UART proxy + read-only Cadence OSPI-NOR driver (Micron/Macronix)
    └── cetus.ld            # Cetus SRAM linker script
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
| `R5_USB_PORT_TYPEC=0` (`USB_PORT=multi`) | Optional | Keeps cold-reset default (`GPIO(17,16) = 0`), routing Fastboot (`18d1:4ee0`) to the **Multi 15-pin front-row USB 2.0 pins (`A1=5V, A2=D-, A3=D+, A5=GND`)**. All Type-C mux code is compiled out (`~24.2 KiB`). |

All macro bounds (`GPIO port <= 22`, `bit < 32`, `100 ms <= R5_USB_TYPEC_FLIP_MS <= 60000 ms`) are enforced at compile time via `_Static_assert`.

## Build

`camera-payload/Makefile` tracks `ACTIVE_TC|USB_PORT|TYPEC_CC|CFLAGS` via `build/.cflags.stamp`, so switching options incrementally automatically rebuilds all affected objects without needing `make clean`.

```sh
# 1. Default build: Camera side USB Type-C with CC1/CC2 auto-flip (~24.8 KiB)
make -C camera-payload
# (or from repository root: make build-fastboot)

# 2. Optional: lock Type-C CC orientation (cc1 or cc2)
make -C camera-payload TYPEC_CC=cc1

# 3. Optional: route Fastboot back to Multi 15-pin front-row USB 2.0 (~24.2 KiB)
make -C camera-payload USB_PORT=multi
# (or from repository root: make build-fastboot USB_PORT=multi)

# Output binary (entry 0xFE020000, <= 64 KiB):
#   camera-payload/build/fastboot.bin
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
