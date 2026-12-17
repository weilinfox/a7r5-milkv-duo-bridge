# Milk-V Duo BootROM UART Bridge (`uart-boot`)

Standalone BootROM serial-boot injector and `"uart_boot 1"` 3-byte framed bridge server built specifically for **Milk-V Duo (CV1800B)** and **Milk-V Duo 256M (SG2002)** to boot the Sony A7R V RAM payload (`camera-payload/build/fastboot.bin` or a custom payload) over the camera's 1.8V Multi-port UART.

> **Clean-Room Policy & Required Local `--unlock-code`:** This repository builds its own clean-room `GPL-2.0-only` `camera-payload/build/fastboot.bin` (zero hardcoded Sony keys or firmware), and intentionally does **not** hardcode the 32-bit CXD90057 BootROM `SET_UNLOCK` value. On Sony A7R V (`ILCE-7RM5`), passing a valid `--unlock-code <u32>` (or setting `UNLOCK_CODE="0xXXXXXXXX"` in your local `/boot/r5-duo/r5-duo.conf` for headless autostart) is **required** for the BootROM to jump to `0xFE020000`. Obtain the value for your camera from the upstream reference repository [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE). You may also pin payload integrity with `--expected-sha256 <64hex>`.

---

## 1. Milk-V Duo Shared Hardware Contract & 1.8V Open-Drain Safety

All Milk-V Duo 40-pin header GPIOs operate in a **3.3V I/O domain**, whereas the Sony A7R V Multi-port serial interface operates in a **1.8V I/O domain**. **Never wire Milk-V Duo pins directly to the camera without external 1.8V level isolation** (such as a dual-supply 1.8V↔3.3V translator or discrete N-MOSFET / Schottky open-drain isolator).

| Milk-V Duo Pin | Physical Pin | CV1800B / SG2002 Signal | Linux `sysfs` GPIO | Function & Direction |
| :--- | :---: | :--- | :---: | :--- |
| **GP4** | Pin 6 | `PWR_GPIO[19]` (`UART2_TX` / `UART4_TX`) | `371` | UART TX (`/dev/ttyS2` default) → 1.8V isolation → Camera Multi RX |
| **GP5** | Pin 7 | `PWR_GPIO[20]` (`UART2_RX` / `UART4_RX`) | `372` | UART RX ← 1.8V isolation ← Camera Multi TX |
| **GP6** | Pin 9 | `PWR_GPIO[23]` | `375` | `RESET` — **strictly software open-drain** (low = `out`/`0`, release = `in` Hi-Z) |
| **GP7** | Pin 10 | `PWR_GPIO[22]` | `374` | Mode / Trigger button input (active-low) |
| **GP8** | Pin 11 | `PWR_GPIO[21]` | `373` | `MULTI_EN` — 1.8V level-shifter `OE` (**default LOW = Hi-Z isolated**, active HIGH only while communicating) |
| **GP12 / GP13** | Pin 16 / 17 | `UART0_TX` / `UART0_RX` | — | **Reserved for Milk-V Duo Linux debug console — rejected & never touched** |

### Open-Drain & Isolation Invariants
- **Linux sysfs (`linux/gpio_ctrl.c`)**:
  - `duo_reset_assert_low()` writes `"low"` (or `"out"` + `"0"`), and `duo_reset_release_hiz()` writes `"in"` (Hi-Z). It **never** writes `"1"` or `"high"`.
  - `duo_multi_en_init()` forces `GP8` (`GPIO 373`) LOW before enabling, and `duo_multi_en_deinit()` always returns it LOW on exit or signal termination.
  - UART0 console GPIO numbers (`496`, `497`, `508`, `509`) are rejected at runtime.
- **C906 MMIO (`rtos-c906/c906_serialboot.c`)**: Clears the pin bit in `SWPORTA_DR` (`0x05021000 + 0x000`) to `0` at all times, toggling only `SWPORTA_DDR` (`0x05021000 + 0x004`) between `1` (drive LOW) and `0` (Hi-Z input).
- **Process Mutual Exclusion (`linux/duo_uart_boot.c`)**: Acquires a non-blocking `flock()` on `/tmp/r5-duo-uart.lock` before touching `/dev/ttyS2` or GPIOs so concurrent invocations (e.g., manual tests vs. background `r5-duo-runner.sh`) fail fast instead of corrupting UART timing.
- **Unlock Code Lookup**: `--unlock-code <u32>` takes precedence; if omitted, `duo_uart_boot` automatically reads `R5_UNLOCK_CODE` from the environment (populated by `r5-duo-runner.sh` from `/mnt/sd/r5-duo/r5-duo.conf`).

---

## 2. Sony CXD90057 BootROM Serial-Boot Protocol (48000 Baud `8O1`)

1. **Optional Integrity Check**: Compute SHA-256 of user-supplied `--payload` and verify against `--expected-sha256` if provided.
2. **Enable Isolation Shifter + Reset / Carrier Entry**:
   - Assert `MULTI_EN` (`GP8 = 1`) for the duration of the session.
   - Pulse `RESET` (`GP6`) low then release to Hi-Z, and start the `48000 baud` **`8O1` (odd parity)** carrier window (`--carrier-before-reset` supported).
3. **Wait `TRANSMIT_START`** (`1200 ms` default, verified on Sony A7R V) for BootROM serial-boot detection.
4. **Stream BootROM Records (`<IHI` + IEEE CRC-32)**:
   - Emits `END_MARKER (0x0123)`, chunked `MEM_WRITE (0x0001)` records targeting eSRAM (`0xFE020000` default), `SET_ENTRY (0xFFFF)`, `SET_UNLOCK (0x0000)` via `--unlock-code` (or `R5_UNLOCK_CODE` env), and closing `END_MARKER (0x0123)`, spaced by `RECORD_GAP` (`15 ms` default) plus a mandatory `5 ms` trailing 4 kHz carrier after the final record.
5. **Switch to Fastboot Console (`115200 baud 8N1`)**: Stop carrier, switch UART to `115200 8N1`, and monitor camera Multi TX for `[mira] fastboot ready` (optionally logging to `--log-out`), then drop `MULTI_EN` back to `0` on exit.

---

## 3. Execution Backends on Milk-V Duo

### Backend A: Linux Hardware UART (`--backend linux`, DW-APB MMIO + `termios2`)
- On Milk-V Duo (`CV1800B`), `linux/uart_dw_mmio.c` maps Synopsys DW-APB UART2 (`0x04160000`) directly via `/dev/mem` under `SCHED_FIFO`, auto-detects the 32-byte FIFO from `DW_CPR (0xF4)`, and achieves `< 3 us` preamble-to-record baud transitions (`20000 8N1` → `48000 8O1`) with zero TX underflows and zero Linux RT throttling.
- Falls back cleanly to Linux `TCGETS2` / `TCSETSW2` (`BOTHER`, `PARENB | PARODD`) in `linux/uart_termios2.c` when MMIO is unavailable, and uses `/dev/ttyS2` at `115200 8N1` for post-injection `[mira] fastboot ready` monitoring.

### Backend B: C906 Small-Core Mailbox Real-Time Engine (`--backend rtos`)
- Uses the Milk-V Duo's second core (**RISC-V C906 @ 700 MHz**) via a clean-room 8-byte mailbox ABI descriptor (`duo_mbox_msg_t`) over `/dev/cvi-rtos-cmdqu`.
- Stages each complete BootROM record via `RECORD_BEGIN` / `RECORD_DATA` / `RECORD_COMMIT` into C906 SRAM, switches `GP4` pinmux to GPIO during bit-banging (restoring `UART2_TX` on `115200`/idle), guards `RTCSYS_GPIO` (`0x05021000`) with the CV1800B hardware spinlock, invalidates C906 D-cache on `TX_SHMEM`, and emits cycle-accurate 4 kHz carrier, 2 kHz preamble, and 11-bit `8O1` 48000-baud open-drain TX (`20.833 us/bit`) using 25 MHz `rdtime` with zero Linux scheduler jitter.
- Pass `--fallback-linux` to automatically fall back to `--backend linux` if `/dev/cvi-rtos-cmdqu` is unavailable.

---

## 4. Building & Testing

### Host Build & Unit Tests (macOS / Linux)
```sh
make -C linux CC=clang test
```

### Cross-Compile Static Binary for Milk-V Duo (`riscv64-linux-musl`)
```sh
# Using zig cc (macOS or Linux):
make -C linux clean all CC="zig cc -target riscv64-linux-musl" LDFLAGS="-pthread -static -s"

# Or using Milk-V official Linux toolchain:
make -C linux clean all CROSS_COMPILE=riscv64-unknown-linux-musl- STATIC=1
```

### Build C906 Small-Core Module (Milk-V Duo SDK)
```sh
make -C rtos-c906 host-check
```

---

## 5. CLI Usage (`duo_uart_boot`)

### Standalone Offline Injection (`inject`)
```sh
./duo_uart_boot inject \
  --uart /dev/ttyS2 \
  --reset-gpio 375 \
  --multi-en-gpio 373 \
  --unlock-code 0xXXXXXXXX \
  --transmit-start-ms 1200 \
  --payload /mnt/sd/r5-duo/fastboot.bin \
  --backend linux \
  --log-out /mnt/sd/r5-duo/logs/uart.log
```
> Replace `0xXXXXXXXX` with the 32-bit BootROM unlock code from [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE). For headless autostart without typing CLI flags, set `UNLOCK_CODE="0xXXXXXXXX"` in your local `/boot/r5-duo/r5-duo.conf` (or `/mnt/sd/r5-duo/r5-duo.conf`).

### `"uart_boot 1"` 3-Byte Framed Bridge Server (`bridge`)
Implements the 3-byte header `[type(1B), len_le16(2B)]` `"uart_boot 1"` wire protocol (`CMD_PING=0x01`, `CMD_RESET=0x02`, `CMD_CARRIER=0x03`, `CMD_BLOB=0x04`, `CMD_BAUD=0x05`, `CMD_UART=0x06`, `EVT_ACK=0x81`, `EVT_ERR=0x82`, `EVT_UART=0x83`) over TCP or serial/PTY:
```sh
# Listen on Milk-V Duo USB Ethernet interface (default: 192.168.42.1:4800)
./duo_uart_boot bridge \
  --listen-tcp 192.168.42.1:4800 \
  --uart /dev/ttyS2 \
  --reset-gpio 375 \
  --multi-en-gpio 373 \
  --backend linux
```

### Built-in Self-Check (`selfcheck`)
```sh
./duo_uart_boot selfcheck
```
