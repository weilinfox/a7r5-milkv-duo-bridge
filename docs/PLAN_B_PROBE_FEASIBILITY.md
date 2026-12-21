# Plan B Pure-RAM RegMatrix Probe & IMX451 `4752x3168` Feasibility Assessment

> **CRITICAL SAFETY & INVALIDATION NOTICE (2026-12-21 — READ [INCIDENT_ROUTE_A_BC0015.md](INCIDENT_ROUTE_A_BC0015.md) FIRST)**
> - The legacy `planb_probe.c` / `opengate_probe.bin` P2S override design wrote to Cetus DRAM `0x0119E240..0x0119E2BF`, which is **NOT scratch RAM** — it is the live NVRAM shadow buffer for `BACKUP.BIN` subsystem `0xbc` item `0x00BC0015`. Blocking only the shutdown save (`0x0095CCFC`) left the SLVS-EC error flush path (`0x00381144 -> 0x0095E046 -> 0x0095DE6A + 0x0095DEB6`) open, causing `P=7` / `P=2` writes to persist to camera flash.
> - **All prior `P=1..7` live hardware observations collected with `opengate_probe.bin` are INVALIDATED** due to `0x00BC0015` persistent contamination.
> - `planb_probe.c`, `r5_planb_probe.h`, and `opengate-probe` build rules have been **permanently removed** from the repository, and the camera's `nflasha2/BACKUP.BIN` + `BACKUP.BAK` have been verified 100% byte-for-byte restored to stock via the isolated recovery payload `opengate_reset_bc0015.bin` (see [INCIDENT_ROUTE_A_BC0015.md](INCIDENT_ROUTE_A_BC0015.md)).
> - **Clean Replacement (`regmatrix_probe.c`)**: Re-testing `P=5/6/7` (`0x46`/`0x44`/`0x43`) now uses the standalone zero-NVRAM pure-RAM payload `make -C camera-payload regmatrix-probe` (Section 3 & 4 below), which patches only `.rodata` `RegMatrix col=11` (4 words `<= 0x01102580`) plus the non-crashing SLVS-EC error bypass at `0x00381144 -> 0x00381170` — **zero writes to `0x0119E040..0x0119E33F`, zero modifications to `0x0095CCFC`, zero code caves**.

**Target Camera**: Sony Alpha 7R V (`ILCE-7RM5`, FW 4.00)  
**Scope**: Clean-Room Route A Pure-RAM `RegMatrix col=11` Sensor Mode Probe (`regmatrix_probe_p5_46.bin` / `p6_44.bin` / `p7_43.bin`) and Architectural Feasibility Evaluation for 2x2-Binned `4752x3168` (3:2 Open Gate) Video Readout.  
**Build / Hardware Invariants**: Zero Sony binaries/keys/unlock codes, zero flash writes (Route A RAM-only, strictly avoiding `0x0119E040..0x0119E33F`), zero FP/NEON instructions in Mira payload, every binary `3980 B <= 7200 B` Cetus 3.0 s SPI budget.

---

## 1. Why `0x0119E240..0x0119E2BF` Is Strictly Forbidden (Post-Mortem Summary)

Firmware 4.00 `cpapp-b.bin` maps `0x0119E040..0x0119E33F` directly to `BACKUP.BIN` subsystem `0xbc` (`0x00BC0016`, `0x00BC0017`, `0x00BC0015` @ `0x0119E240`, `0x00BC0018`, `0x00BC001C` @ `0x0119E300`). In factory NVRAM, `0x00BC0015` is all `0xFF` and `0x00BC001C` is all `0x00`. Because SLVS-EC error handling (`0x00381144 -> bl 0x0095E046`) immediately calls `Backup_write_multi(0xbc)` (`0x0095DE6A`) and `sync_subsystem(0xbc)` (`0x0095DEB6`), **Route A payloads are strictly forbidden from ever writing to `0x0119E040..0x0119E33F`** (see [INCIDENT_ROUTE_A_BC0015.md](INCIDENT_ROUTE_A_BC0015.md)).

All sensor register probing must instead patch Cetus `.rodata` `RegMatrix` (`0x011024B4..0x01102D6B`, far below `0x0119E040`) directly in DRAM before `KRNE`.

---

## 2. Verified IMX451 Register Matrix (`RegMatrix` `0x011024B4`)

Values extracted directly from `cpapp-b.bin` `RegMatrix` (`0x011024B4`) across representative full-frame / APS-C / binned readout columns:

| Reg | Page | Function | `C01` (FF 3:2 3x3 LV `3168x2112`, `idx=5,12`) | `C06` (FF 16:9 3x3 FHD `3168x1782`, `idx=15`) | `C10` (1.24x 4K 2x2 `3840x2160`, `idx=21`) | `C11` (`0x0880`/`0x08C0` 4K `idx=23,24`) |
|---|---|---|---|---|---|---|
| `0x0001` | Page 3 | Readout / Binning Mode Code | `0x49` | `0x47` | `0x45` | `0x45` |
| `0x0005` | Page 0 | `WINWV_EN` / `ZAF_WIN` Control | `0x00` | `0x04` | `0x05` | `0x04` |
| `0x0006/07` | Page 3 | `WINWV_ST` (Vertical Window Start, LE `u16`) | `0x0047` (`71`) | `0x0047` (`71`) | `0x0445` (`1093`) | `0x0047` (`71`) |
| `0x0008/09` | Page 3 | `WINWV` (Vertical Window Height, LE `u16`) | `0x0c7a` (`3194`) | `0x0c7a` (`3194`) | `0x043d` (`1085`) | `0x0c7a` (`3194`) |
| `0x000e` | Page 3 | `ZAF_WIN` / PDAF Param 0 | `0x00` | `0x05` | `0x0b` | `0x05` |
| `0x0010` | Page 3 | `ZAF_WIN` / PDAF Param 1 | `0x00` | `0x1c` | `0x16` | `0x1c` |

**Key Structural Hypothesis**: Stock video Modes `23` (`0x0880`, 25p/30p) and `24` (`0x08C0`, 24p) both use `RegMatrix col=11` (`0x01102DC8 == 0x0B`), setting `0x0001 = 0x45`, `0x0005 = 0x04`, `WINWV = 0x0c7a` (`3194`), `0x000e = 0x05`, and `0x0010 = 0x1c`. The clean pure-RAM `regmatrix_probe` binaries patch only those 4 `.rodata` words in `RegMatrix col=11` plus the non-crashing SLVS-EC error return at `0x00381144` — leaving Mira ISP/encoder, `av-cam.bin`, `initrd.img`, `0x0095CCFC`, and `0x0119E040..0x0119E33F` 100% stock and untouched.

---

## 3. Pure-RAM `regmatrix_probe` Matrix (`make -C camera-payload regmatrix-probe`)

Implemented in `camera-payload/chainload/regmatrix_probe.c` (uncompressed bare-metal AArch64 linked via `mira.ld` @ `0xFE020000`, strictly isolated from `all` / `chainload` / `opengate`, zero Open Gate / `av-cam` / `initrd` / `og_patch` / LZMA, zero `0xFE04EB00` hook, zero code cave). Each binary polls read-only load sentinels (`+0x00FFADC8 == 0x0B` and `+0x00854CFC == 0xF8C0F001`), pre-image verifies all 5 target words before writing anything, and applies 5 atomic writes + per-word `dc cvac` + `dsb sy` + per-word non-posted PCIe readback:

| Binary (`camera-payload/build/`) | `PROBE_REG0001` | 5 Patched Cetus VAs (`cpapp-b.bin`) | Size (`<= 7200 B`) | SHA-256 |
|---|---|---|---|---|
| `regmatrix_probe_p5_46.bin` | `0x46` | `0x00381144 -> b.n 0x381170; nop`, `0x011024C0[3]=0x46`, `0x011024F0[3]=0x00`, `0x01102568[3]=0x00`, `0x01102580[3]=0x00` | `3,980 B` (uncompressed) | `7314f774abe83199199427902eba9030ea07d3773ec51c150314d95e6e46868d` |
| `regmatrix_probe_p6_44.bin` | `0x44` | `0x00381144 -> b.n 0x381170; nop`, `0x011024C0[3]=0x44`, `0x011024F0[3]=0x00`, `0x01102568[3]=0x00`, `0x01102580[3]=0x00` | `3,980 B` (uncompressed) | `dede30d86cf2485c5b154852f8b4fc7d2317bc5cd77ef08edc5f059e2eabc195` |
| `regmatrix_probe_p7_43.bin` | `0x43` | `0x00381144 -> b.n 0x381170; nop`, `0x011024C0[3]=0x43`, `0x011024F0[3]=0x00`, `0x01102568[3]=0x00`, `0x01102580[3]=0x00` | `3,980 B` (uncompressed) | `869b4467967f7fb31b01bb96840b38fa0a42e72025f165ebb25c768c587713bb` |

---

## 4. Clean Re-Test Hardware Observation Protocol (`P=5/6/7`)

Because `regmatrix_probe_*.bin` leaves `av-cam.bin`, `initrd.img`, `libmpr.so`, and all Open Gate hooks completely untouched, the camera runs 100% stock video pipelines (`3840x2160` 16:9 in 4K 24p/30p) while substituting only IMX451 `RegMatrix col=11` and skipping `0x0095E046` SLVS-EC error flash flush / `ElectrostaticError` crash (`0x00381144 -> 0x00381170`).

### 4.1 Self-Contained Mac + Milk-V Duo Command Sequence

**On Mac** (build all 3 clean probes and upload to Milk-V Duo over USB-RNDIS `192.168.42.1`):
```zsh
# 1. Build all 3 standalone pure-RAM probes (3980 B each <= 7200 B, 0 FP/NEON)
make -C /Users/hachi/Documents/a7r5-research/milkv-duo-r5-bridge/camera-payload regmatrix-probe

# 2. Upload chosen probe (p5_46 / p6_44 / p7_43) to Milk-V Duo SD storage
PROBE=p7_43
ssh root@192.168.42.1 'cat > /mnt/sd/r5-duo/regmatrix_probe_'${PROBE}'.bin && sha256sum /mnt/sd/r5-duo/regmatrix_probe_'${PROBE}'.bin' \
  < /Users/hachi/Documents/a7r5-research/milkv-duo-r5-bridge/camera-payload/build/regmatrix_probe_${PROBE}.bin
```

**On Milk-V Duo** (stop background bridge service, load `UNLOCK_CODE`, inject `regmatrix_probe_${PROBE}.bin` within Cetus's `SPI 1st` window, then power on camera in 4K 24p/30p Movie mode):
```sh
PROBE=p7_43
/etc/init.d/S99z-r5-duo-bridge stop 2>/dev/null || true
killall -9 r5-duo-runner.sh duo_uart_boot 2>/dev/null || true
[ -f /etc/r5-duo.conf ] && . /etc/r5-duo.conf
[ -f /mnt/sd/r5-duo/r5-duo.conf ] && . /mnt/sd/r5-duo/r5-duo.conf
[ -f /boot/r5-duo/r5-duo.conf ] && . /boot/r5-duo/r5-duo.conf
/opt/r5-duo/bin/duo_uart_boot inject \
  --uart /dev/ttyS2 --reset-gpio 375 --multi-en-gpio 373 \
  --unlock-code "$UNLOCK_CODE" \
  --transmit-start-ms 700 --record-gap-ms 5 --ready-timeout-ms 500 --no-wait-ready \
  --payload /mnt/sd/r5-duo/regmatrix_probe_${PROBE}.bin \
  --log-out /tmp/regmatrix_probe_${PROBE}.log
```

---

## 5. Final Live Probe Results & Plan B Closure Verdict (2026-12-21)

> **INVALIDATED LEGACY DATASET (2026-12-21)**: All earlier `P=1..7` observations recorded using the deleted `opengate_probe.bin` (`planb_probe.c`) are **VOID / INVALIDATED** because the unblocked SLVS-EC error path (`0x00381144 -> 0x0095E046`) persisted dirty P2S override data into `nflasha2/BACKUP.BIN` (`0x00BC0015`) across reboots (see [INCIDENT_ROUTE_A_BC0015.md](INCIDENT_ROUTE_A_BC0015.md)).

### 5.1 Clean Pure-RAM Re-Test Results (`regmatrix_probe_*.bin`, 100% Restored Baseline)

Executed on physical Sony A7R V (`ILCE-7RM5`, FW 4.00) **after** `verify_nflasha2.bin` confirmed 100% byte-for-byte stock restoration of `BACKUP.BIN` / `BACKUP.BAK`, using the three `0e25672a`-signed pure-RAM `regmatrix_probe` binaries (`3,980 B` each, zero `0x0119E040..0x0119E33F` writes, `0x00381144 -> b.n 0x00381170` safe return):

| Probe | `Reg 0x0001` | Size (`<= 7200 B`) | SHA-256 | Clean Baseline Live Hardware Observation | Post-Reboot Recovery | Status |
|---|---|---|---|---|---|---|
| `regmatrix_probe_p5_46.bin` | `0x46` | `3,980 B` | `7314f774...` | 无可用取景（No usable LiveView） | Normal reboot -> 100% stock | **FAIL** (`0x46` unusable) |
| `regmatrix_probe_p6_44.bin` | `0x44` | `3,980 B` | `dede30d8...` | 无可用取景（No usable LiveView） | Normal reboot -> 100% stock | **FAIL** (`0x44` unusable) |
| `regmatrix_probe_p7_43.bin` | `0x43` | `3,980 B` | `869b4467...` | 输出异常红屏（All-red color anomaly） | **Normal reboot -> 100% stock**（零持久化、零 NVRAM 污染） | **FAIL** (`0x43` unusable) |

### 5.2 Formal Final Conclusion (Plan B Closed -> Converge to Plan A `C01`)

1. **Pure-RAM Safety Verified on Real Hardware**: Across all three clean runs — including `P=7` (`0x43`), which previously persisted dirty state via `0x0095E046` — normal power-cycling immediately returned the camera to 100% stock behavior, empirically confirming that `.rodata` `RegMatrix col=11` patching + `0x00381144 -> b.n 0x00381170` achieves **zero persistence and zero NVRAM contamination**.
2. **IMX451 `2x2` Full-Frame 3:2 (`4752x3168`) Ruled Out Under FW 4.00**: Across all tested documented and undocumented IMX451 `Reg 0x0001` mode codes (`0x43`, `0x44`, `0x45`, `0x46`), **none** provides a usable `2x2` full-frame 3:2 (`4752x3168`) video readout on FW 4.00 (`0x45` is silicon-cropped to `16:9`; `0x46` and `0x44` yield no usable LiveView; `0x43` produces an unusable all-red frame anomaly).
3. **Plan B Formally Closed**: Plan B (`2x2` `4752x3168` sensor mode probing) is **officially closed (`CLOSED / NOT VIABLE`)**. All Open Gate engineering effort now **fully converges on Plan A (`C01` `3x3` full-frame 3:2 `3168x2112` readout -> `3072x2048` 4K 3:2 in `opengate_mvp1.bin`)**.

---

## 6. Architectural Feasibility Evaluation for 3:2 Open Gate Video

Analysis combining verified FW 4.00 Cetus (`cpapp-b.bin`) sensor tables (`01_sensor_readout.md`) and Mira HEVC/XAVC encoder constraints (`03_hevc_encoder_xavc_mux.md`):

### 6.1 IMX451 `4752x3168` Readout Timing & SLVS-EC Bandwidth

- **Interface & Readout Rate**: IMX451 outputs `4752x3168` (`2x2` binned full-frame 3:2, `15.05 MP/frame`, 12-bit) over **8-lane SLVS-EC Link 0** with `TotH = 4800`, `RdLines ~ 1641` (line period `~13.67 us` at `INCK`), yielding an active readout / **rolling shutter time of `22.43 ms`**.
- **Stock Timing Columns (`HMAX`/`VMAX` with `SVR = 2`)**:
  - `24p` (`60 Hz` grid): `HMAX = 492`, `VMAX = 3050` (`41.68 ms` frame period) -> **Blanking margin `19.25 ms` (`46.2%`)** — **HIGHLY FEASIBLE**.
  - `25p` (`50 Hz` grid): `HMAX = 493`, `VMAX = 2920` (`39.94 ms` frame period) -> **Blanking margin `17.51 ms` (`43.8%`)** — **HIGHLY FEASIBLE**.
  - `30p` (`60 Hz` grid): `HMAX = 492`, `VMAX = 2440` (`33.35 ms` frame period) -> **Blanking margin `10.92 ms` (`32.7%`)** — **FEASIBLE** (`> 10 ms` margin comfortably accommodates 3:2 vertical readout).
  - `60p` (`16.67 ms` frame period): `22.43 ms > 16.67 ms` — **PHYSICALLY INFEASIBLE** in full `2x2` 3:2 without vertical skipping (`30p` max).

### 6.2 Output / Encoder Targets: `3840x2560` vs `4736x3152` vs `4752x3168`

| Candidate Output | Aspect | Megapixels | `W % 64` / `H % 16` | DMM Pool (`Tier 3 8K`) | `libmpr.so` / Codec Status | Feasibility Verdict |
|---|---|---|---|---|---|---|
| **`3840x2560`** (`0x0F00 x 0x0A00`) | True `3:2` | `9.83 MP` | `0` / `0` | Fits cleanly (`<= 33.18 MP`, `<= 995.3M pix/s` at 30p = `294.9M pix/s`) | `W <= 4096`, `Vsize_Core0 = 1280` (`% 32 == 0`), L6.0 `180`, triggers high-clock DFS (`W>=3840 && H>=2160`), passes `libmpr.so` (`0x223FFC`) **without width-guard bypass**; oversampled `1.24x` from `4752x3168`! | **PRIMARY TARGET** (cleanest NLE compatibility & zero encoder hacks). |
| **`4736x3152`** (`0x1280 x 0x0C50`) | `~1.5025:1` (`3:2`) | `14.93 MP` | `0` / `0` | Fits inside Tier 3 8K pool (`14.93 MP <= 33.18 MP`, `447.8M pix/s` at 30p) | `Vsize_Core0 = 1600`, `74 x 64` width, **blocked by `libmpr.so` `0x223FA8` `W <= 4096` guard** and `libXavcMp4` muxer resolution/profile tables unless bypassed in Phase 3; near 1:1 sensor pixel readout (`8 px` horizontal / vertical trim). | **SECONDARY TARGET** (requires `libmpr.so` + `libXavcMp4` Phase-3 patch). |
| **`4752x3168`** (raw `1:1`) | Exact `3:2` | `15.05 MP` | `4752 % 64 = 16` (**FAILS** `0x3E7898`) | Fits Tier 3 8K pool | Violates `INPUT_BUFFER_WIDTH_RESTRICTION` (`0x3E7898`: `fmt 9/13` 10-bit packed requires `canvas_size_x % 64 == 0`) & `W <= 4096` unless wrapped in `4800`-stride canvas + `InputCrop` + `libmpr.so` bypass. | **INFERIOR TO `4736x3152`** unless ISP outputs `4800` stride with `4752` crop. |

### 6.3 PDAF (`ZAF_WIN`), Thermal / Power Envelope, & Phase-3 Delta

- **PDAF (`ZAF_WIN`)**: `C11` (`0x0880`/`0x08C0`) normally sets `0x0005=0x04`, `0x000e=0x05`, `0x0010=0x1c`. The pure-RAM `regmatrix_probe` binaries zero `0x0005/0x000e/0x0010` (`0x00`) in `.rodata` `RegMatrix col=11` to prevent out-of-range PDAF window faults when probing alternate `Reg 0x0001` mode codes (`0x46`/`0x44`/`0x43`). Any future Phase-3 Plan B effort must recalibrate `ZAF_WIN` vertical window registers (`0x000e`/`0x0010`) proportionally to `~3168` lines after a clean post-recovery `regmatrix_probe` identifies a viable `Reg 0x0001` mode.
- **Thermal & Power Envelope**: Reading `3168` lines instead of `2672` / `2160` cropped lines increases SLVS-EC active duty cycle by `+18%..+46%` (`RS = 22.43 ms` vs `~15-18 ms`), and encoding `3840x2560` (`+18.5%` pixels vs `3840x2160`) or `4736x3152` (`+80%` pixels) raises ISP/HEVC power by an estimated **~0.5-1.0 W** (still far below A7R V's `8K 24p` `7680x4320` thermal load, `33.18 MP`, where the body sustains continuous 8K recording).
- **Status & Engineering Convergence**: With `0x43`/`0x44`/`0x45`/`0x46` cleanly ruled out on a verified stock baseline (Section 5.1–5.2), Plan B is **formally closed** and Section 6 is retained solely as architectural reference. Active Route A Open Gate development focuses exclusively on **Plan A (`C01` `3x3` full-frame 3:2 `3168x2112` -> `3072x2048` in `opengate_mvp1.bin`)**.
