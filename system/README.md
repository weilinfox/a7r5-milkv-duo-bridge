# Milk-V Duo System Integration & Autostart Guide

This directory contains the Buildroot + BusyBox POSIX `/bin/sh` system scripts, SysVinit service, `/mnt/system/auto.sh` hook, configuration template, and deployment tools for running the standalone **Sony A7R V bridge** on **Milk-V Duo (CV1800B / Duo 256M)**.

> **Safety First:** The default boot mode is strictly **`readonly`** (Read-Only Backup & Verify). Autostart **never** writes to or flashes camera eMMC on boot.

---

## 1. Directory Layout

```text
system/
├── README.md                        # This guide
├── init/
│   ├── r5-duo.conf                  # Main config template (/etc/r5-duo.conf)
│   ├── auto.sh                      # Official Milk-V Duo /mnt/system/auto.sh hook
│   └── S99z-r5-duo-bridge           # BusyBox SysVinit service (start|stop|restart|status)
├── bin/
│   ├── duo-pinmux-setup.sh          # GP8 OE LOW + GP6 Hi-Z RESET + GP7 button + GP4/GP5 UART
│   ├── duo-usb-host.sh              # USB Host <-> USB Device (RNDIS SSH) mode switcher
│   ├── duo-led.sh                   # Onboard Blue LED (auto GPIO 440/354) countable status patterns
│   ├── duo-expand-rootfs.sh         # Automatic boot-time online SD rootfs expander (parted + resize2fs)
│   ├── r5-duo-runner.sh             # Main orchestrator (default BACKUP_SCOPE=full one-shot camera dump)
│   └── r5-duo-fulldump.sh           # Manual CLI wrapper for one-shot full camera dump
└── deploy/
    ├── install-to-duo.sh            # Deploy via SSH (192.168.42.1) or local --rootfs-dir
    └── verify-system-scripts.sh     # Syntax (sh -n), POSIX, and --dry-run verification suite
```

---

## 2. Milk-V Duo Pinmux & GPIO Contract

| Milk-V Duo Pin | Header Pin | Function | Linux Device / Sysfs | Safety / Notes |
|---|---|---|---|---|
| `GP4` | Pin 6 | Camera UART TX (`UART2_TX`, or `UART4_TX`) | `/dev/ttyS2` (configurable) | Configured via `duo-pinmux`; connect through 1.8V open-drain / level-shifter circuit |
| `GP5` | Pin 7 | Camera UART RX (`UART2_RX`, or `UART4_RX`) | `/dev/ttyS2` (configurable) | Configured via `duo-pinmux`; connect through 1.8V level-shifter circuit |
| `GP6` | Pin 9 | Camera RESET GPIO | `GPIO 375` (`direction=in`) | **Forced to Input / Hi-Z at boot** so camera is never held in reset or driven with 3.3V |
| `GP7` | Pin 10 | Mode / Trigger Button | `GPIO 374` (active-low input) | Enabled by default (`ENABLE_MODE_BUTTON="1"`): press `SW1` (LOW) at boot for Debug/Bridge mode (2 blinks + RNDIS SSH), open (HIGH via external `10 kΩ` pull-up) for `readonly`; set `ENABLE_MODE_BUTTON="0"` in `/boot/r5-duo/r5-duo.conf` on a bare Duo without pull-up |
| `GP8` | Pin 11 | 1.8V Level-Shifter `OE` (`MULTI_EN`) | `GPIO 373` (`direction=out`, `0`) | **Forced LOW (Hi-Z isolated) at boot/idle/exit**; driven HIGH only during active UART TX/RX |
| `GP12` / `GP13` | Pin 16 / 17 | Debug UART0 Console | `/dev/ttyS0` | **STRICTLY UNTOUCHED** (enforced on pin names, `/dev/ttyS0`, and GPIOs `496/497/508/509`) |
| Onboard Blue LED | Onboard | Status Indicator | `LED_GPIO="auto"` (`440` Duo 64M / `354` Duo 256M) | Auto-detected from `/mnt/system/blink.sh*` or board model; conflicting `blink.sh` disabled automatically |

If your Milk-V Duo image maps `GP4`/`GP5` to `UART4` instead of `UART2`, set the following in `/mnt/sd/r5-duo/r5-duo.conf`:

```sh
UART_TX_FUNC="UART4_TX"
UART_RX_FUNC="UART4_RX"
UART_DEV="/dev/ttyS4"
```

---

## 3. LED Status Code Table (`GPIO 440` / `XGPIOC24`)

Milk-V Duo's factory Buildroot image sources `/mnt/system/blink.sh` from `/etc/init.d/S99user` (`. /mnt/system/blink.sh &`), which also toggles GPIO 440. `install-to-duo.sh` and `/mnt/system/auto.sh` rename `/mnt/system/blink.sh` to `/mnt/system/blink.sh.disabled` so `S99user` skips it cleanly.

| Pattern (`duo-led.sh`) | Visual Signal | Meaning |
|---|---|---|
| `slow` | Slow blink (1 Hz) | Standby / Waiting for camera (`GP8=0` isolated; in `readonly`: Multi UART + `USB1` to camera; in `opengate` with `OPENGATE_WAIT_BUTTON="1"`: waiting for `GP7` trigger) |
| `fast` | Fast blink (5 Hz) | Active operation (`readonly`: dumping & dual-hash verifying; `opengate`: injecting `opengate_mvp1.bin` over Multi UART — do not unplug) |
| `on` | **Solid ON** | **`readonly`: Backup & SHA-256 + SHA-512 cold-readback SUCCEEDED; `opengate`: one-shot RAM injection SUCCEEDED** (`opengate_ok`) |
| `double` | 2 blinks + 1.2s pause | Debug / UART Bridge mode (`SW1` held LOW at boot) |
| `err-payload` (`error`) | 3 blinks + 1.5s pause | Missing/invalid `fastboot.bin` or `opengate_mvp1.bin`, SHA-256 mismatch, or invalid `UNLOCK_CODE` / `opengate` config (`err_payload` / `err_config`) |
| `err-space` | 4 blinks + 1.5s pause | SD card full (even after automatic first-boot expansion; old backups never deleted) |
| `err-io` | 5 blinks + 1.5s pause | Camera transfer error, SD card readback dual-hash mismatch, or UART injection failure (`err_io`) |
| `off` | LED OFF | Service stopped |

---

## 4. Operating Modes & Pure-C Fallback

Configured via `R5_MODE` in `/etc/r5-duo.conf` or overridden on the TF card at `/mnt/sd/r5-duo/r5-duo.conf` (or FAT32 `/boot/r5-duo/r5-duo.conf`, highest priority):

1. **`readonly` (Factory Default — Headless Safe Read-Only Backup & Verify)**
   - **Boot self-check & auto-expand**: Configures pinmux (`GP8=0` Hi-Z isolated, `GP6` RESET Hi-Z, `GP4`/`GP5` UART), runs `duo-expand-rootfs.sh --auto` (automatically expands `/dev/mmcblk0p2` online on fresh SD cards when >= 128 MiB unallocated space exists after the last partition; zero SSH required), verifies `/mnt/sd/r5-duo/fastboot.bin` (`3 blinks` if missing) and pre-flight free space (`4 blinks` if full; existing backups are never auto-deleted), then switches USB to **Host** mode.
   - **Standby loop**: When no camera is detected yet, Milk-V Duo does **not** report an error — it holds `GP8=0` isolated with a **1 Hz slow blink** and probes periodically until `18d1:4ee0` enumerates over the camera's side USB Type-C port (`USB1`, default; or Multi front-row USB 2.0 if built with `USB_PORT=multi`). (Connect Multi UART + `USB1` while the camera is OFF, then turn the camera ON.)
   - **Active backup & dual-hash cold readback (`fast` 5 Hz)**: Once `18d1:4ee0` appears, queries `--check-darwin` + `oem partition`, validates exact total dump budget + ext4 headroom against `df` (`4 blinks` + clean camera reboot if insufficient), and dumps via atomic `.part` files with unconditional **SHA-256 + SHA-512** wire-vs-cold-disk readback verification. Under default `BACKUP_SCOPE="full"` (live-verified **~20 min**, `~1.95 GiB` including MicroSD cold-readback dual hashing; ensure camera battery >= 25%), dumps Mira & Cetus BootROMs, XTS key, full Cetus OSPI-NOR (`64 MiB`), eMMC `boot0`/`boot1`, `nflasha2` (decrypted + raw), complete raw eMMC user area (`1.74 GiB`), and captures a passive `20 s` stock cold-boot UART log right after rebooting the camera (`BACKUP_SCOPE="minimal"` runs a `~20 s` `nflasha2` + BootROM backup). Writes `SHA256SUMS.txt`, `SHA512SUMS.txt`, and `/mnt/sd/r5-duo/LAST_STATUS.txt`, drops `GP8=0`, turns the Blue LED **Solid ON**, and stops (never loop-resets the camera).
2. **`opengate` (Offline Boot-Time Pure-RAM Open Gate Auto-Injection)**
   - **Zero USB Host / Fastboot dependency & zero flash writes**: Injects `opengate_mvp1.bin` strictly into camera RAM over the 1.8V Multi UART (`GP4`/`GP5` + `GP6` RESET + `GP8` `MULTI_EN`) by calling `duo_uart_boot inject --no-wait-ready` with Cetus `SPI 1st` window timing (`--transmit-start-ms 700 --record-gap-ms 5 --ready-timeout-ms 500`, configurable via `OPENGATE_TRANSMIT_START_MS`, `OPENGATE_RECORD_GAP_MS`, `OPENGATE_READY_TIMEOUT_MS`), logging UART diagnostics to `OPENGATE_LOG_OUT` (default `${LOG_DIR}/opengate-last.log` or `/var/log/r5-duo/opengate-last.log`). Never touches USB Host/Fastboot and never writes camera eMMC or OSPI-NOR (power-cycling restores 100% stock firmware).
   - **Payload resolution & validation**: Checks `OPENGATE_PAYLOAD_PATH` (`/mnt/sd/r5-duo/opengate_mvp1.bin`) and automatically falls back to FAT32 `${BOOT_DATA_DIR}/opengate_mvp1.bin` (`/boot/r5-duo/opengate_mvp1.bin`) so macOS/Windows users can copy `opengate_mvp1.bin` directly onto the FAT32 boot partition. Strictly validates `UNLOCK_CODE` (missing/malformed writes `STATE=err_config` to `LAST_STATUS.txt` and flashes `err-payload` 3 blinks), validates optional `OPENGATE_PAYLOAD_SHA256` (64 hex chars, case-insensitive; mismatch writes `err_payload`), and validates `OPENGATE_WAIT_BUTTON` / timing integers (`err_config`).
   - **Per-boot anti-loop guard & optional `GP7` button trigger**: Records `/var/run/r5-duo/opengate.done` on the first run of each Milk-V Duo boot so unattended service restarts never loop-reset the camera (`--once` overrides this guard for manual runs). Set `OPENGATE_WAIT_BUTTON="1"` in `r5-duo.conf` to wait with `LED=slow` and `GP8=0` (`MULTI_EN` Hi-Z isolated) until `GP7` is triggered (`duo_uart_boot ... --wait-button --button-gpio 374`). On success (`rc=0`), drops `GP8=0`, sets LED **Solid ON**, and writes `STATE=opengate_ok` to `LAST_STATUS.txt` (mirrored to `/boot/r5-duo/LAST_STATUS.txt`).
   - **Important**: `R5_MODE="readonly"` remains the factory default. Enable `opengate` explicitly via `install-to-duo.sh --mode opengate` or by setting `R5_MODE="opengate"` in `r5-duo.conf`; reset back to factory default at any time with `install-to-duo.sh --mode readonly` or `R5_MODE="readonly"`.
3. **`bridge` (UART Bridge / Recovery Mode)**
   - Configures pinmux and launches `duo_uart_boot` in bridge mode (`uart_boot 1`).
   - Leaves Milk-V Duo USB untouched by default (`BRIDGE_ENABLE_USB_HOST="0"`), preserving RNDIS/CDC-NCM SSH access at `192.168.42.1`.
   - Can be entered at boot without editing config by **holding `GP7` (Pin 10) LOW** while powering on Milk-V Duo.
4. **`manual` (Manual / Trigger-on-Demand Mode)**
   - Configures pinmux and USB Host, then idles with a slow 1 Hz blink.
   - Trigger a single safe backup either via SSH (`r5-duo-runner.sh --once --mode readonly`) or by pressing `GP7` LOW (`MANUAL_BUTTON_TRIGGER="1"`).

### Pure-C Default Backend (Zero Python Overhead)

`R5_BACKEND="c"` is the default in `/etc/r5-duo.conf` so Milk-V Duo runs the fast, zero-dependency static binaries `/opt/r5-duo/bin/duo_uart_boot` and `/opt/r5-duo/bin/r5_fastboot_cli` directly.
- Set `R5_BACKEND="auto"` to use `python3` + `/opt/r5-duo/python/r5_duo_workflow.py` when present and fall back to pure C otherwise.
- Set `R5_BACKEND="python"` to require the Python workflow explicitly.

---

## 5. USB Host vs. RNDIS SSH Mode Switching

Out of the box, Milk-V Duo's Buildroot image configures its USB controller in **Device** mode (CDC-NCM/RNDIS USB Ethernet at `192.168.42.1`) for SSH development. Because Milk-V Duo has a single USB OTG controller, switching to **Host** mode to talk to the camera's USB Fastboot interface (`18d1:4ee0`, routed to the side USB Type-C port by default, or Multi front-row USB 2.0 with `USB_PORT=multi`) disconnects USB SSH.

`duo-usb-host.sh` manages both directions cleanly:

```sh
# Inspect current OTG role, configfs gadgets, USB devices, and usb0 IP
/opt/r5-duo/bin/duo-usb-host.sh status

# Switch to USB Host mode (uses /etc/uhubon.sh host if present, or tears down
# /sys/kernel/config/usb_gadget and writes 'host' to /proc/cviusb/otg_role)
/opt/r5-duo/bin/duo-usb-host.sh host

# Switch back to USB Device (RNDIS SSH at 192.168.42.1) from UART0 console
/opt/r5-duo/bin/duo-usb-host.sh device
```

**Important Hardware Notes for Milk-V Duo & Carrier PCB (`sony-injector`):**
- **NEVER plug cables into both carrier `USB1` and Milk-V Duo's onboard Type-C port at the same time — not even an unplugged/open-ended cable!** On the carrier PCB, `USB1` `D+/D-` is wired directly in parallel with Duo's onboard Type-C `D+/D-` pads (`CN1`/`CN2`). Leaving even an open-ended cable plugged into the unused port creates a high-speed stub / capacitive load that breaks USB signaling:
  - **Debug / SSH mode (RNDIS / CDC-NCM `192.168.42.1`)**: Unplug `USB1` completely (not even an open-ended cable) before connecting Duo's onboard Type-C to your computer; otherwise RNDIS / USB-NCM Ethernet will **not appear** on the host PC.
  - **Camera Host / Backup mode**: Unplug Duo's onboard Type-C completely before connecting `USB1` to the camera; otherwise camera enumeration fails with `usb 1-1: device descriptor read/64, error -71`.
- **Fastboot (`18d1:4ee0`) USB port selection (both live-verified on A7R V)**:
  - **Default (`USB_PORT=typec`, `R5_USB_PORT_TYPEC 1` in `camera-payload/include/r5_config.h`)**: Switches A7R V's USB 2.0 D+/D- mux (`GPIO Port 17 Bit 16`) and CC1/CC2 polarity flip mux (`GPIO Port 13 Bit 1`, auto-flip; optional fixed `TYPEC_CC=cc1|cc2`) so Fastboot `18d1:4ee0` enumerates directly over the **camera's side USB Type-C port** at 480 Mbps High-Speed (Multi only needs the 4 UART wires; connect carrier `USB1` to the camera's side Type-C port with a standard USB-C cable).
  - **Optional Multi front-row USB 2.0 (`make build-fastboot USB_PORT=multi`, or `R5_USB_PORT_TYPEC 0` in `camera-payload/include/r5_config.h`)**: Keeps Mira's cold-reset default so DWC3 (`18d1:4ee0`) routes to the **Multi 15-pin front-row USB 2.0 pins (`A1=5V, A2=D-, A3=D+, A5=GND`)** (see [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE)).
- **Connect `USB1` and Multi UART BEFORE turning the camera power ON**: Plug the cables while the camera is powered OFF, then switch the camera ON. Hot-plugging `USB1` after the camera has already booted into shooting mode is unreliable and unsupported.
- Provide 5V VBUS power to the USB Host port (`USB1`) when connecting the camera USB cable.
- If you ever lock yourself out of USB-NCM/RNDIS SSH while Milk-V Duo is in `readonly` / USB Host mode, either:
  1. Connect to the **Debug UART0 console** (`USB2` onboard CH343G / `GP12`/`GP13`, 115200 8N1) and run `/opt/r5-duo/bin/duo-usb-host.sh device`, **or**
  2. Hold **`SW1` / `GP7` (Pin 10) LOW** during boot to enter `bridge` mode (which keeps USB-NCM SSH enabled at `192.168.42.1`), **or**
  3. Edit `/mnt/sd/r5-duo/r5-duo.conf` on a computer to set `R5_MODE="bridge"`.

---

## 6. TF Card Data Layout

```text
/mnt/sd/r5-duo/
├── r5-duo.conf              # Optional user override config (editable on PC; /boot/r5-duo/r5-duo.conf takes highest priority)
├── fastboot.bin             # Built from camera-payload/ (GPL-2.0-only, 0 hardcoded keys)
├── opengate_mvp1.bin        # Optional Route A pure-RAM Open Gate payload (used when R5_MODE="opengate"; fallback: /boot/r5-duo/opengate_mvp1.bin)
├── LAST_STATUS.txt          # Flat summary of most recent run (STATE: ok|opengate_ok|standby|err_*, LED, FREE_MIB, BACKUP_DIR)
├── backups/
│   └── seq_0001_YYYYMMDD-HHMMSS/ # Collision-free read-only backup folder
│       ├── darwin.txt
│       ├── cetus.txt                     # Cetus agent status + OSPI-NOR JEDEC ID & size (full)
│       ├── partitions.txt
│       ├── sdm2_partition_table.raw.bin  # Raw 4-sector SDM2 partition table
│       ├── bootrom.bin                   # Mira (CXD90057) 48 KiB Mask BootROM
│       ├── cetus_bootrom.bin             # Cetus (CXD90058) 48 KiB Mask BootROM (full)
│       ├── cetus_ospi_nor.bin            # Full Cetus OSPI-NOR Flash, e.g. 64 MiB (full)
│       ├── emmc_boot0.bin                # eMMC boot0 / nflashaB0 (exact EXT_CSD size, full)
│       ├── emmc_boot1.bin                # eMMC boot1 / nflashaB1 (exact EXT_CSD size, full)
│       ├── emmc_xts_key.bin  # Runtime-derived 64-byte eMMC AES-256-XTS key (raw, 0600)
│       ├── emmc_xts_key.hex  # Runtime-derived eMMC AES-256-XTS key (key1/key2 hex, 0600)
│       ├── nflasha2.bin      # Decrypted FAT12 nflasha2 image (0x55AA verified)
│       ├── nflasha2.raw.bin  # Raw AES-256-XTS ciphertext (offline re-decryptable)
│       ├── emmc_user_part0..3_*.raw.bin  # Complete 1.74 GiB raw eMMC user area (full)
│       ├── coldboot_uart.log             # Passive 20s stock cold-boot UART log (full)
│       ├── SHA256SUMS.txt    # Verified SHA-256 manifest (wire == cold disk readback)
│       └── SHA512SUMS.txt    # Verified SHA-512 manifest (wire == cold disk readback)
└── logs/
    ├── latest.log           # Symlink to most recent run log
    ├── opengate-last.log    # Default UART diagnostic log for R5_MODE="opengate" (OPENGATE_LOG_OUT)
    └── r5-duo-*.log         # Timestamped orchestrator logs
```

> **Payload & Required Local `UNLOCK_CODE` Policy:** `make build-fastboot` compiles `camera-payload/build/fastboot.bin` directly from this repository's `camera-payload/` (`GPL-2.0-only`, zero hardcoded Sony keys), and `install-to-duo.sh` automatically deploys it to `/mnt/sd/r5-duo/fastboot.bin` (and `/boot/r5-duo/fastboot.bin` when writable). When deploying with `--mode opengate` (or `--opengate-payload FILE`), `install-to-duo.sh` also deploys `opengate_mvp1.bin` to `/mnt/sd/r5-duo/opengate_mvp1.bin` and `/boot/r5-duo/opengate_mvp1.bin`; if missing or invalid at boot in `readonly` / `opengate` mode, Milk-V Duo flashes **3 blinks + 1.5s pause (`err-payload`)** and mirrors `LAST_STATUS.txt` to both `/mnt/sd/r5-duo/LAST_STATUS.txt` and `/boot/r5-duo/LAST_STATUS.txt`.
>
> **Required on A7R V (`UNLOCK_CODE`):** Because this clean-room repository intentionally omits proprietary Sony constants, `UNLOCK_CODE=""` is blank in the template. However, the CXD90057 BootROM requires a valid 32-bit `SET_UNLOCK` record before jumping to RAM (`0xFE020000`) in both `readonly` and `opengate` modes — leaving it blank in `opengate` mode immediately halts with `STATE=err_config` (`err-payload` 3 blinks). Obtain the 32-bit unlock code for your camera model from the upstream reference repository [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE) and set `UNLOCK_CODE="0xXXXXXXXX"` once in your local `/boot/r5-duo/r5-duo.conf` (or `/mnt/sd/r5-duo/r5-duo.conf`, CRLF-safe for macOS/Windows editing). Optional `PAYLOAD_SHA256` / `OPENGATE_PAYLOAD_SHA256` (64-hex pin), `OPENGATE_WAIT_BUTTON="1"`, and `ENABLE_MODE_BUTTON="0"` (if using a bare Duo without external pull-up on `GP7`) can also be configured in the same file.

---

## 7. Deployment to Milk-V Duo

### Option A — Deploy Over RNDIS SSH (Default `root@192.168.42.1`)

Connect Milk-V Duo to your computer over USB (RNDIS/CDC-NCM SSH active), then run:

```sh
# Preview deployment without modifying Milk-V Duo
./system/deploy/install-to-duo.sh --dry-run

# Default factory mode (R5_MODE="readonly"): deploy scripts, compiled binaries
# (including camera-payload/build/fastboot.bin), config, SysVinit service, and /mnt/system/auto.sh
./system/deploy/install-to-duo.sh --host root@192.168.42.1 --require-binaries

# Optional: configure R5_MODE="opengate" and deploy opengate_mvp1.bin for offline boot-time RAM injection
./system/deploy/install-to-duo.sh --host root@192.168.42.1 --require-binaries \
    --mode opengate --opengate-payload camera-payload/build/opengate_mvp1.bin

# Reset back to factory default R5_MODE="readonly" at any time
./system/deploy/install-to-duo.sh --host root@192.168.42.1 --mode readonly
```

### Option B — Deploy Directly to a Mounted Milk-V Duo SD Card

If your Milk-V Duo TF card rootfs (and optional FAT boot/data partition) is mounted locally:

```sh
./system/deploy/install-to-duo.sh \
    --rootfs-dir /mnt/duo-rootfs \
    --boot-dir /mnt/duo-boot
```
(Add `--mode opengate --opengate-payload camera-payload/build/opengate_mvp1.bin` to stage `R5_MODE="opengate"` and copy `opengate_mvp1.bin` to both `/mnt/sd/r5-duo/` and the FAT32 `/boot/r5-duo/` partition, or `--mode readonly` to reset back to factory default.)

### Managing the Service on Milk-V Duo

`install-to-duo.sh` installs the SysVinit service at `/etc/init.d/S99z-r5-duo-bridge` (so it starts **after** Milk-V Duo's `/etc/init.d/S99user`) along with the idempotent `/mnt/system/auto.sh` hook.

```sh
/etc/init.d/S99z-r5-duo-bridge status
/etc/init.d/S99z-r5-duo-bridge stop
/etc/init.d/S99z-r5-duo-bridge start
/etc/init.d/S99z-r5-duo-bridge restart
```

---

## 8. Host Verification Suite

Run the syntax, BusyBox POSIX compliance, safety-guard, and `--dry-run` verification suite (**90 assertions**) on your workstation before deploying:

```sh
./system/deploy/verify-system-scripts.sh
```

---

## 9. Troubleshooting

| Symptom | Likely Cause | Resolution |
|---|---|---|
| LED blinks **3× + pause** (`err-payload`) right after boot | Missing/empty `fastboot.bin` or `opengate_mvp1.bin`, SHA-256 mismatch (`PAYLOAD_SHA256` / `OPENGATE_PAYLOAD_SHA256`), or invalid/missing `UNLOCK_CODE` / timing config in `opengate` mode (`STATE=err_config`) | Check `/mnt/sd/r5-duo/LAST_STATUS.txt` (or `/boot/r5-duo/LAST_STATUS.txt`), deploy the required binary (`make build-fastboot` / `make build-opengate` + `install-to-duo.sh`), and verify `UNLOCK_CODE="0x..."` in `r5-duo.conf`. |
| LED blinks **4× + pause** (`err-space`) | SD card full even after automatic boot-time rootfs expansion | Move old backups off `/mnt/sd/r5-duo/backups/` (existing backups are never auto-deleted). |
| LED blinks **5× + pause** (`err-io`) | USB drop mid-backup, missing runtime binary/UART, SD card cold-readback dual-hash mismatch, or `opengate` UART injection failure | Re-seat USB/Multi cables, inspect SD card health, or check `/mnt/sd/r5-duo/LAST_STATUS.txt` and `/mnt/sd/r5-duo/logs/opengate-last.log`. |
| LED stays in **slow 1 Hz blink** (`slow`) | In `readonly`: standby waiting for camera `18d1:4ee0` (`GP8=0` isolated) or blank `UNLOCK_CODE`; in `opengate` with `OPENGATE_WAIT_BUTTON="1"`: waiting for `GP7` button press (`GP8=0` isolated) | Verify `UNLOCK_CODE="0x..."` in `r5-duo.conf`; for `readonly`, unplug Duo onboard Type-C, connect Multi UART + `USB1` while camera is OFF, then turn camera ON; for `opengate` with `OPENGATE_WAIT_BUTTON="1"`, trigger `GP7`. |
| LED flickers erratically / ignores patterns | Default `/mnt/system/blink.sh` still sourced by `S99user` | Rename it: `mv /mnt/system/blink.sh /mnt/system/blink.sh.disabled` and reboot (note: `chmod -x` does not stop `. /mnt/system/blink.sh`). |
| Cannot SSH to `192.168.42.1` after installing | Milk-V Duo booted into `readonly` Work Mode (USB Host) | Push `SW1` (`GP7` Pin 10 LOW) before booting to enter Debug/Bridge mode (2 blinks, keeps RNDIS SSH), or use UART0 console (`GP12`/`GP13`). |
| First `MULTI_EN` pulse resets camera without starting backup; second pulse logs `usb 1-1: error -71` then backup starts | Normal timing recovery: 1st probe caught power-on transient, camera began stock boot, 2nd probe interrupted stock USB enumeration and triggered automatic `dwc2` `reset-host` | No action needed — wait for 5 Hz fast blink to finish and turn Solid ON (~20 min for `BACKUP_SCOPE="full"`, ~20 s for `minimal`). Any mid-backup error automatically reboots the camera cleanly (`REBOOT_CAMERA_AFTER_BACKUP="1"`). |
