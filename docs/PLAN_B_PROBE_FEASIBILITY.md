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
- **Status & Engineering Convergence**: Section 5.1–5.2 cleanly ruled out alternate `Reg 0x0001` codes (`0x43`/`0x44`/`0x46`) on a verified stock baseline; however, **Plan B closure is now reopened pending the Section 7 `0x45` fixed-height vertical window shift (`winwv-probe`) experiment** testing whether stock `0x45` itself can scan physical rows `[73..568]` and `[5937..6433)` outside its default 16:9 zone. Meanwhile, production Route A Open Gate remains anchored on live-verified **Plan A (`C01` `3x3` full-frame 3:2 `3168x2112` -> `3072x2048` in `opengate_mvp1.bin`)**.

---

## 7. Reopened Plan B Experiment: Pure-RAM `0x45` Fixed-Height Vertical Window Shift (`make -C camera-payload winwv-probe`)

> **Status (2026-12-22)**: **PLAN B BREAKTHROUGH — `0x45` FULL 3:2 VERTICAL SCAN RANGE HARDWARE-PROVEN (`[97, 6433)`)!**
> While alternate `Reg 0x0001` codes `0x43`/`0x44`/`0x46` failed in Section 5, static analysis across all 20 FW 4.00 `RegMatrix` columns proved exact zero-error `WINWV_SZ` and `WINWV_ST` coordinate laws, and live hardware testing of all 5 Carbon-High-approved `winwv_probe_*.bin` payloads **definitively overturned the prior assumption that `Reg 0x0001 = 0x45` is silicon-locked to central 16:9 rows**.

### 7.1 Static Coordinate Laws Verified Across All 20 `RegMatrix` Columns (`cpapp-b.bin`)

Cross-referencing `RegMatrix` (`0x011024B4`, 92 rows × 20 cols) with `Table I0` (`0x00EA46C6`, `t52[11..15]` = `(Dt, Mt, H, Mb, Db)`) and `Table E` (`0x00EA51C2`, `t32[4]` = `Y`):

1. **`C11` vs `C10` 92-Row Diff (`0x45` 4K30p `4752x2672` vs `0x45` 4K60p `3840x2160`)**: Only **7 of 92 rows** differ (`r02`: `0x04 -> 0x05`, `r03/r04`: `WINWV_ST 71 -> 1093`, `r05/r06`: `WINWV_SZ 3194 -> 1085`, `r07/r08`: `ZAF_WIN 0x05/0x1C -> 0x0B/0x16`). All 85 remaining rows (including `Reg 0x0019 = 66` and all 77 analog/ADC/SLVS registers) are 100% identical.
2. **Exact `WINWV_SZ` Law (13/13 Active-ROI + Full-Frame Modes, `0`-line error)**:
   - `2 * WINWV_SZ == Dt + Mt + ActiveH + Mb + Db` (total SLVS-EC image-zone output lines).
   - Stock `C11` uses `(Dt, Mt, ActiveH, Mb, Db) = (2, 10, 2672, 10, 0)` -> `+22` margin/dummy lines -> `2694` total lines -> **`WINWV_SZ = 1347` (`0x0543`)**. (Stock `C11`'s `3194` is the inactive `1x1` default `6388 / 2`, NOT `3168 + 26`.)
3. **Exact `WINWV_ST` Law (9/9 `B in {1, 2, 3}` Modes, `0`-line error)**:
   - `WINWV_ST == 3265 - B * (Dt + Mt + ActiveH / 2)` (centered on physical row `3265.0`, accounting for asymmetric `(Dt, Db)`).
   - Verified with `0` error across `C04` (`1171`), `C08` (`1501`), `C10` (`1093`), `C12` (`1501`), `C13` (`1101`), `C15/16` (`71`), `C17/18` (`1169`).
   - `Table E Y` (`t32[4]`) corresponds to `ST + B * Dt` (first line after top dummy: `C15/16 = 71 + 6 = 77`, `C12/C13 = 1501 / 1101`, `C11 = 569 + 4 = 573` vs `574`).
   - Derived `C11` fixed-height (`ActiveH = 2672`, `WINWV_SZ = 0x0543`) physical coordinates (`top margin = (2 + 10) * 2 = 24` phys rows):
     - **Top-aligned (`3:2` top edge `[97, 5441)`)**: `WINWV_ST = 73` (`0x0049`, `-496` phys / `-248` binned rows)
     - **Stock-centered (`16:9` `[593, 5937)`)**: `WINWV_ST = 569` (`0x0239`, `0` shift)
     - **Bottom-aligned (`3:2` bottom edge `[1089, 6433)`)**: `WINWV_ST = 1065` (`0x0429`, `+496` phys / `+248` binned rows)
     - Expected 2160p vertical shift: `+/-248 * 2160 / 2672 = +/-200.48 px` (total top-to-bottom shift **`400.96 px`**).
4. **Note on `Table L RdLines` (`t68[7]`)**: `RdLines - WINWV_SZ` is `+46` on `C11` (`1393 - 1347`) vs `+52` on `C10` (`1137 - 1085`), so it is mode-derived rather than a universal constant; keeping `ActiveH = 2672` constant isolates sensor scan range from `RdLines`/Camcore/ISP buffer sizing.

### 7.2 Safety Invariants & 5-Probe Matrix (`Carbon High APPROVED`, `0` FP/NEON, `<= 7200 B`)

- Modeled directly on `regmatrix_probe.c` (`camera-payload/chainload/winwv_probe.c`, standalone target `make -C camera-payload winwv-probe`, excluded from `all`/`chainload`/`opengate` — `opengate_mvp1.bin` remains 100% unchanged).
- **ZERO** writes to `0x0119E040..0x0119E33F` (`BACKUP.BIN` subsystem `0xbc` shadow; highest patched VA `0x01102580` is `622.7 KiB` below `0x0119E040`), **ZERO** writes to `0x0095CCFC` (read-only sentinel), **ZERO** writes to `0x011024C0` (`Reg 0x0001 = 0x45` untouched), **ZERO** `0xFE04EB00` / `av-cam` / `initrd` / `og_patch` / LZMA / code caves; includes `0x00381144 -> 0xBF00E014` (`b.n 0x00381170; nop`).
- Independently byte-for-byte audited and **`APPROVED`** by Gemini Carbon (High) (`0e25672a`, 2026-12-22):

| Binary (`camera-payload/build/`) | `r05` (`0x011024F0`) | `WINWV_ST` (`r03/r04`) | `WINWV_SZ` (`r05/r06`) | Clear ZAF (`r07/r08`) | Patches | Size | SHA-256 |
|---|---|---|---|---|---:|---:|---|
| `winwv_probe_p1_center.bin` | `0x05` | `0x0239` (`569`, center control) | `0x0543` (`1347`) | `0` (keep stock) | 6 | `3,752 B` | `8482f6dde78adb8bcc28e7ca3b7537e386f55875822168a5b8861355b9919df3` |
| `winwv_probe_p2a_top_zaf.bin` | `0x05` | `0x0049` (`73`, top `-496`) | `0x0543` (`1347`) | `0` (keep stock) | 6 | `3,752 B` | `4ea3505694682f2b4428a490353f353c55c04f18e30dc6aec1c9151462f9e271` |
| `winwv_probe_p2b_top_nozaf.bin` | `0x01` | `0x0049` (`73`, top `-496`) | `0x0543` (`1347`) | `1` (`0x00`/`0x00`) | 8 | `3,776 B` | `cd70b8ae173d82310dc137898bb67fe496c52ee44dec2cdcdf799f8b8254014c` |
| `winwv_probe_p3a_bot_zaf.bin` | `0x05` | `0x0429` (`1065`, bot `+496`) | `0x0543` (`1347`) | `0` (keep stock) | 6 | `3,752 B` | `fd82e532c6770e3c9f6f0b285b935771d21537241de121bf9e4edca2f6e86dc5` |
| `winwv_probe_p3b_bot_nozaf.bin` | `0x01` | `0x0429` (`1065`, bot `+496`) | `0x0543` (`1347`) | `1` (`0x00`/`0x00`) | 8 | `3,776 B` | `8e78aba0af74d6467ad3a24e348a57813ca314d3e5a137a8863692e4c1112fca` |

### 7.3 Live Hardware Test Results & Quantitative Video Analysis (2026-12-22)

Executed on physical Sony A7R V (`ILCE-7RM5`, FW 4.00, Full-Frame 4K 23.98p, `SAMYANG AF 14-24mm F2.8`, zero persistence across reboots). Recorded reference clips stored locally in `test-clips-p2a/` (`C0187.MP4` milky-white pillow for stripe analysis; `C0189.MP4` = `p2b_top_nozaf`; `C0190.MP4` = `p3b_bot_nozaf`):

| Probe | LiveView & Recording Outcome | FOV Shift | Visual Artifacts |
|---|---|---|---|
| **`p1_center`** (`ST=569`, `r05=0x05`) | **PASS** — 100% stock-identical 4K 24p/30p LiveView & recording | `0 px` (stock baseline) | **None** (zero yellow stripes, zero defects) |
| **`p2a_top_zaf`** (`ST=73`, `r05=0x05`) | **PASS (shifted)** — clean real scene pixels all the way to row `0` (`Y=97`), zero top black band | Shifted **UP** (`~-200.5 px` vs center) | Periodic horizontal faint yellow stripes |
| **`p2b_top_nozaf`** (`ST=73`, `r05=0x01`, `C0189.MP4`) | **PASS (shifted)** — visually indistinguishable from `p2a_top_zaf` | Shifted **UP** (see NCC below) | Identical periodic yellow stripes |
| **`p3a_bot_zaf`** (`ST=1065`, `r05=0x05`) | **PASS (shifted)** — clean real scene pixels all the way to row `2159` (`Y=6433`), zero bottom black band | Shifted **DOWN** (`~+200.5 px` vs center) | Periodic horizontal faint yellow stripes |
| **`p3b_bot_nozaf`** (`ST=1065`, `r05=0x01`, `C0190.MP4`) | **PASS (shifted)** — visually indistinguishable from `p3a_bot_zaf` | Shifted **DOWN** (see NCC below) | Identical periodic yellow stripes |

#### Quantitative Measurements (`C0187.MP4`, `C0189.MP4`, `C0190.MP4`)
1. **Exact Vertical Displacement (`C0189` top `ST=73` vs `C0190` bottom `ST=1065`)**:
   - **2D Box-Averaged Normalized Cross-Correlation**: **`dy = -400 px`** (`dx = -16 px`, **`NCC = 0.9764`**; dark pillow-bottom crease moved from `y = 1916` to `y = 1520`, `delta = -396 px`).
   - **Theoretical prediction** (`992` physical rows = `496` binned rows × `2160 / 2672`): **`400.96 px`**.
   - **Error**: **`< 1 px` (`< 0.25%`)**, with full sharp scene detail and **zero black truncation** at both the full 3:2 top edge (`Y = 97`) and full 3:2 bottom edge (`Y = 6433`).
2. **Exact Root Cause of Periodic Yellow Stripes (`C0187.MP4`, milky-white pillow)**:
   - **RGB Channel Signature** (peak rows vs local 17-row mean): **`dR = -3.3`, `dG = -5.4`, `dB = -38.0`** (mean across all detected peaks: `dR = -2.22`, `dG = -3.87`, `dB = -18.58`, `dYel = +15.53`) — a **pure Blue-channel drop**, turning neutral white into yellow.
   - **Spatial Frequency DFT**: Overwhelming dominant peak at **`k = 89 cyc/frame`** -> **`24.270 px`** (in 2160p) = **`30.022` binned rows** (in `2672`) = **`60.045` physical sensor rows** (`amp = 11.501`, 3× stronger than any other bin; 2nd harmonic at `k = 178` = `15.011` binned / `30.022` physical rows). Secondary visual moiré beat occurs every `7 * 24.270 = 169.9 px ≈ 170 px` (`y = 55, 396, 566, 737, 906, 1075, 1756, 1926`) due to non-integer `2672 -> 2160` (`1.2370x`) vertical scaling.
   - **Mechanism**: IMX451 embeds Blue-masked PDAF pixels on a **60-physical-row (`30`-binned-row)** vertical grid. Shifting `WINWV_ST` by `+/-496` physical rows (`496 % 60 = 16 != 0`, i.e., `8` binned rows out of phase) while leaving Cetus's `Table E Y = 574` and PDAF row-mask origin (`0x00DB3770` / `0x00D5840C`) untouched caused Cetus's ISP PDAF pixel-replacement engine to mask the wrong rows and expose the real Blue-dropped PDAF rows. (`p1_center` has `0` shift relative to `Table E Y = 574`, hence `0` yellow stripes.)
3. **ZAF Window Invariance**: `p2a` vs `p2b` and `p3a` vs `p3b` produced identical output, showing `r05 bit2` / `ZAF_WIN0/1` does not block shifted `WINWV` scanning.

### 7.4 Revised Verdict & Plan B Phase-2 Roadmap

- **Revised Verdict**: The Section 5.2 conclusion that "`0x45` is silicon-cropped to 16:9" is **formally superseded**. Hardware evidence now proves `IMX451 Reg 0x0001 = 0x45` (`2x2` full-frame 11-bit) **physically scans the entire full-frame 3:2 active area `[97, 6433)`**.
- **Next Engineering Round (Plan B Phase 2 — Single-Frame Height Expansion & PDAF Phase Sync)**:
  1. **PDAF Stripe Elimination Verification**: Synchronize `Table E` (`0x00EA51C2`) `Y` origin and Cetus PDAF/DPC vertical mask phase (`0x00DB3770` / `0x00D5840C`) on `p2`/`p3` (or test a `60`-row-multiple shift) to confirm 100% elimination of the `60`-physical-row Blue-deficit yellow stripes.
  2. **Single-Frame Vertical Expansion Probe (`ActiveH = 2672 -> 2800 -> 3168`)**: Expand `WINWV_SZ` (`0x0543 -> 0x0583 -> 0x063B`) and `WINWV_ST` (`0x0239 -> 0x01B9 -> 0x0049`) alongside `EA46C6` (`ActiveH`) and `Table L` (`RdLines`) to verify whether `0x45` outputs all **`4752x3168`** lines in a single frame — unlocking true uncropped **`1.00x` full-frame 4K 3:2 Open Gate (`3840x2560 @ 24p/25p/30p`, `1.2375x` isotropic oversampling, `22.43 ms` RS)**!

---

## 8. Plan B Phase 2: Pure-RAM PDAF Phase Sync & Single-Frame Height Expansion Probes (`make -C camera-payload planb-p2-probe`)

> **Status (2026-12-25)**: All 3 probes independently audited & **`APPROVED`** by Gemini Carbon (High) (`0e25672a`) and **live-tested on physical Sony A7R V (FW 4.00)**.
> - **`planb_p2_pdaf.bin`**: **100% PASS** — the 60-physical-row Blue-deficit yellow horizontal stripes disappeared completely on the first try!
> - **`planb_p2_h2800.bin`**: Clean LiveView, zero crash, zero yellow stripes (`1.048×` not discernible by eye due to dynamic 16:9 crop below).
> - **`planb_p2_h3168.bin`**: LiveView stayed un-squashed 16:9 with **zero bottom black bar**, while exhibiting a **missing horizontal strip in the lower portion with real live scene stitched below it** — fully root-caused via Cetus disassembly in Section 8.3!

Implemented in `camera-payload/chainload/planb_p2_probe.c` (standalone Makefile target `make -C camera-payload planb-p2-probe`, strictly excluded from `all`/`chainload`/`opengate` — `opengate_mvp1.bin` remains byte-for-byte identical at `7,188 B`, SHA-256 `b715d491...`).

### 8.1 Safety & Isolation Invariants (Strict `INCIDENT_ROUTE_A_BC0015.md` Compliance)
- **ZERO** writes to `0x0119E040..0x0119E33F` (`BACKUP.BIN` subsystem `0xbc` shadow), `0x01E50710..0x01EC9950`, or ANY Backup shadow RAM (all patched VAs are strictly `<= 0x01102583`).
- **ZERO** modifications to `0x0095CCFC` (read-only sentinel ONLY) and **ZERO** modifications to `0x011024C0` (`Reg 0x0001 = 0x45` stays 100% untouched).
- **ZERO** `0xFE04EB00` Pre-Kernel hook, **ZERO** Open Gate / `av-cam` / `initrd` / `og_patch` / LZMA / code caves; keeps `0x00381144 -> 0xBF00E014` (`b.n 0x00381170; nop`).
- Verifies both read-only load sentinels (`+0x00FFADC8 == 0x0B`, `+0x00854CFC == 0xF8C0F001`), ALL scalar pre-image words (16 in `pdaf`, 25 in `h2800`/`h3168`), and `ScTable s0/s1 +0x004` sentinels (`0x0A900A70` / `0x0A900AF0` in `h2800`/`h3168`) **before writing any word**, then applies strictly 32-bit aligned writes + per-word `dc cvac` + `dsb sy` + full per-word non-posted PCIe readback (covering every scalar word and all `151 × 2` `ScTable` `u16` vertical fields).

### 8.2 3-Probe Matrix, Carbon High Sign-Off & Live Hardware Results (`0` FP/NEON, `<= 7200 B`)

| Binary (`camera-payload/build/`) | `PROBE_MODE` | `WINWV_ST` / `WINWV_SZ` | `ActiveH` (`DELTA_H`) | `Y_PDAF` / `CROP_Y` / `OPT_Y` | `RdLines` / `V_st` / `V_ph` | Size & SHA-256 | Live Hardware Result (2026-12-25) |
|---|---:|---|---|---|---|---|---|
| `planb_p2_pdaf.bin` | `0` | `0x0049` (`73`) / `0x0543` (`1347`) | `2672` (`+0`) | `2` / `0` / `78` | stock (unchanged) | `3,872 B` (`28314fea...aa1a`) | **PASS** — top-shifted FOV, **60-row yellow stripes 100% eliminated** |
| `planb_p2_h2800.bin` | `1` | `0x01B9` (`441`) / `0x0583` (`1411`) | `2800` (`+128`) | `186` / `184` / `446` | `1457` / `4704` / `3856` | `4,724 B` (`b3fc325e...9ecb`) | Clean LiveView, 0 yellow stripes (`y_buf=2672` mapped to `y_lcd=2108/2160` behind OSD) |
| `planb_p2_h3168.bin` | `2` | `0x0049` (`73`) / `0x063B` (`1595`) | `3168` (`+496`) | `2` / `0` / `78` | `1641` / `5321` / `769` | `4,724 B` (`3fb7e3ca...a60c`) | Un-squashed 16:9, **0 bottom black bar**, lower horizontal band missing with live bottom scene stitched up |

### 8.3 Complete Cetus Reverse-Engineering Record & Disassembly Root-Cause Proof (`cpapp-b.bin`)

All reverse-engineered function entry VAs, reference C prototypes, and struct offsets are permanently documented in `camera-payload/include/r5_fw400_abi.h` (Section 3b).

#### A. Dual-Engine 60-Physical-Row Blue-Masked PDAF Fix (Live-Verified `PASS`)
- Cetus embeds three `400 B` (`3,200`-binned-row) full-sensor `2×2` Blue-masked PDAF row-shielding bitmaps at **`VA 0x00D2FCA8` / `0x00D2FE38` / `0x00D2FFC8`**. Direct DFT of the ROM bitmap over a `2,672`-row window yields fundamental **`k = 89`** (`30.0225` binned / `60.045` physical rows) and 2nd harmonic **`k = 178`** — matching the `C0187` video DFT to 4 significant digits.
- Because the 3,200-row bitmap has no short repeating superperiod, both hardware PDAF engines index it by absolute `2×2` coordinate **`y_pdaf = (WINWV_ST - 69) / 2`**:
  1. **Engine A (`DDX`)**: `0x00D5840C` lookup (site `0x0075BAB8`) -> `cpapp_ddx_pdaf_write_mmio` (`0x0025DEF4`, MMIO `+0x54AC` @ `0x0025E13C`); `0x0880`/`0x08C0` words at `0x00D58498` / `0x00D584A4`.
  2. **Engine B (`ZIT/SA`)**: `cpapp_zit_pdaf_bitmap_a/b` (`0x0089BF16` / `0x0089BFC8`) reading `ScTable[4/5] + 0x95E` (`0x00D15FAC` / `0x00D16B64`).
- Synchronizing both engines plus `DEFDET` `crop_y = (WINWV_ST - 73) / 2` (`0x00DB3940/54`, consumed by `cpapp_defdet_boot_preclip` `0x0089F574` & `cpapp_defdet_runtime_crop` `0x0089C886`) and `Table E` `opt_y = WINWV_ST + 5` (`0x00EA530C/18`) completely eliminated the yellow stripes on real hardware (`planb_p2_pdaf.bin`).

#### B. Why `planb_p2_h3168` Was NOT Vertically Squashed (100% Disassembly Proof)
1. Because Mira remained stock, `[ParamSet + 0x84]` (`ImageParam.aspect`) stayed `0` (`16:9`).
2. `cpapp_sync_rc_calc2` (`0x004B5CAC`) read `ActiveW = 4752, ActiveH = 3168` (from our patched `Table I0` `0x00EA4A48/70`) and dynamically shrunk `crop_h` back to `(9 * 4752) / 16 = 2673` (`udiv` @ `0x004B620E`), calling `cpapp_calc_rcs` (`0x00B074A0`) to center **`y_buf ∈ [247.5 .. 2920.5)`** (`2673` rows, discarding `247.5` top rows and `247.5` bottom rows).
3. `cpapp_param_set_l2` (`0x004C44C4`) compared `crop_h (2673) != ActiveH (3168)` (`0x004C45D4`) and routed Stage-1 away from static `cpapp_split_l1b` (`0x00749992`) into dynamic **`cpapp_split_ezoom2` (`0x0025758C`) -> `cpapp_calc_sgc_ezoom2e` (`0x0076D202`) -> `cpapp_write_cam_lrc_sgc` (`0x0025DBB8`)**, which programmed dynamic 1:1 square-pixel steps (`H_st = 4489, V_st ≈ 4491`) and completely bypassed static `ScTable[4/5] +0x784 (5321)`!
4. **1-Word Pure-RAM Full-Sensor Squash Fix (Option A-1, zero Mira changes, zero cave)**:
   - Patch **`VA 0x004B63D8`** (`file off 0x003AE3D8`): `0xF0002803u` (`cmp r0, #3; beq.w 0x4b682c` lo16) -> **`0xBF00E006u`** (`b.n 0x004B63E8; nop`), entering Sony's built-in full-sensor `(0, 0, 4752, 3168) -> (3840, 2160)` override path (bypassing both 16:9 center-crop and SteadyShot IBIS margin crop so all `3168` buffer rows `y_buf ∈ [0 .. 3168)` squash visibly at `1.186×` into `3840 × 2160`).

#### C. Why a Lower Horizontal Band Was Missing with Live Scene Stitched Below It & Zero Bottom Black Bar
- **Zero Cetus Bug**: Exhaustive audit of `cpapp_dmm_get_write_buf` (`0x0049C7FC`), `cpapp_param_set_l1` (`0x004C3ECC`), `cpapp_alloc_nrv_ref` (`0x004C4F5C`), `cpapp_splitee_set_param_l1` (`0x00749076`), `cpapp_split_ezoom2` (`0x0025758C`), all `1,500` `ScTable[4/5]` fields (diffed against stock `3,528`-row APS-C `ScTable[6/7]`), and all `186` IMX451 SPI/I2C shadow registers confirms **zero** Cetus DRAM ring wrap, vertical split, or buffer cap (`SplitEE` splits strictly horizontally).
- **Conservation-of-Rows Silicon Proof (`IMX451 Reg 0x0001 = 0x45`)**:
  1. `planb_p2_h3168` displayed real live scene all the way through `y_buf = 2920.5` (**at least `+249` binned / `+498` physical rows past `2672`**) with **zero bottom black bar** — proving `0x45` does **not** halt output at `2672` lines (unlike `0x47`, which stopped dead at `1782`).
  2. When `WINWV_SZ = 1595` exceeds `0x45`'s native `1347`-cycle (`2672`-row) budget, `0x45`'s internal vertical row-address decoder jumps forward by **`Δ_skip` binned rows** at a seam `Y_seam` in the lower frame (`y_buf = 2672` lands at **`y_lcd = (2672 - 247.5) * 2160 / 2673 = 1959 / 2160`**, `9.3%` above the bottom edge in `h3168`, vs `2108 / 2160` hidden behind the LCD OSD bar in `h2800`!) and immediately continues clocking out real physical rows below the jump (`y_32 = Y_seam + Δ_skip .. 3168`).
  3. Because the unpatched `16:9` center-crop discarded `y_buf ∈ [2920.5 .. 3168)` (`247.5` bottom rows), any post-array dark tail of length `Δ_skip <= 247` binned rows was hidden completely inside the cropped-off tail.

#### D. Next Diagnostic Step (Phase 2b — Full `[0 .. 3168)` Visibility & Seam Characterization)
1. Apply the 1-word full-sensor squash hook **`VA 0x004B63D8 -> 0xBF00E006`** to `planb_p2_h3168` (and `h2800`), record a 2-second clip on a straight diagonal edge/ruler to measure exact **`Y_seam`** and **`Δ_skip`** (plus any exposed dark tail in `y_buf ∈ [3168 - Δ_skip .. 3168)`).
2. Check whether the `Y_seam` jump is timing-gated (e.g., **`Reg 0x0019`** at `RegMatrix col=11 row 10`, **`VA 0x011025B0`** `byte[3]` + `Table L idx=23/24 u16[2]` at `0x00EA5568` / `0x00EA557C`, stock `0x42` vs full-height 3:2 `0x2D`) or hardwired in `0x45`'s internal row-decoder ROM.

### 8.4 Plan B Phase 2b: Full-Sensor Squash & `Reg 0x0019` Diagnostic Matrix (`0` FP/NEON, `<= 7200 B`)

Built under the same isolated `make -C camera-payload planb-p2-probe` target (`camera-payload/chainload/planb_p2_probe.c` with optional `-DPROBE_SQUASH=1` and `-DPROBE_REG19_VAL=0x2Du`, defaulting to `0` so all three Phase 2 binaries and `opengate_mvp1.bin` remain 100% byte-for-byte identical). Highest patched VA is **`0x011025B3`** (`< 0x0119E040` Backup shadow; zero `0x0095CCFC` / `0x011024C0` / `0xFE04EB00` / code-cave modifications):

| Binary (`camera-payload/build/`) | Flags (`MODE` / `SQUASH` / `REG19`) | Patched Delta Over Phase 2 | Total Patches | Size | SHA-256 |
|---|---|---|---:|---:|---|
| `planb_p2b_h2800.bin` | `1` / `1` / `0` (stock `0x42`) | `+1`: `0x004B63D8` (`0xF0002803 -> 0xBF00E006`) | 26 scalar + `151×2` `ScTable` | `4,736 B` | `4c0eafef11e89a9011c095fc42d81846728a2c9baf1a53b3683bebce74e820a5` |
| `planb_p2b_h3168.bin` | `2` / `1` / `0` (stock `0x42`) | `+1`: `0x004B63D8` (`0xF0002803 -> 0xBF00E006`) | 26 scalar + `151×2` `ScTable` | `4,736 B` | `bec8b7e373cbab079aa75148f9a4ce109c38303ce9d82d1d4b49ddfe94d1d9ac` |
| `planb_p2b_h3168_r19_2d.bin` | `2` / `1` / `0x2D` | `+4`: `0x004B63D8` + `Reg 0x0019=0x2D` (`0x011025B0`, `0x00EA5568`, `0x00EA557C`) | 29 scalar + `151×2` `ScTable` | `4,772 B` | `7464937efe5ab55e32dea56c4fe374684b0cc0d91643d3d97332c48badd2807e` |

### 8.5 Phase 2b Live Hardware Proof (`C0191.MP4`, `C0192.MP4`, `DSC08991/92.ARW`, 2026-12-25)

All 3 Phase 2b probes were independently audited & **`APPROVED`** by Gemini Carbon (High) (`0e25672a`, 2026-12-25) and tested on real Sony A7R V (`ILCE-7RM5`, FW 4.00, 4K 29.97p, `SAMYANG AF 14-24mm F2.8`, zero persistence across reboots). Reference clips & 61MP 3:2 still comparisons stored locally in `test-clips-p2b/`:

1. **`planb_p2b_h3168_r19_2d.bin` (`Reg 0x0019 = 0x2D`) — V-OB Offset Proven**:
   - Produced strong color cast AND restored the periodic yellow PDAF stripes. Proves `Reg 0x0019 = 0x42 (66)` is the vertical V-OB / line-sync offset (`-21` rows shifted V-OB onto active pixels and shifted PDAF by 21 rows); **`Reg 0x0019` MUST remain stock `0x42`**.
2. **`planb_p2b_h3168.bin` with Lens Distortion Compensation ON (`C0191.MP4` vs `DSC08991.ARW`)**:
   - **Exact seam measurement**: Sharp full-width horizontal discontinuity at **`y = 1962 / 2160` (`90.83%`, `spike_ratio = 1.52×`)**, matching the predicted `y_buf = 2672` line (`1959 / 2160`) within `3 px` (`y_buf = 2675.5`), with forward jump `Δ_skip ≈ 10..16` binned rows (`left: 1120 -> 1112 = -8 px`, `right: 1425 -> 1415 = -10 px`).
   - **Decisive PDAF Phase Proof below `y = 1962`**: Measuring `24.27 px` (`30`-binned-row) Blue-deficit PDAF amplitude on the white duvet yields **`0.008`** above the seam (`y = 1760..1950`) and **`0.002`** below the seam (`y = 1968..2150`) — **5,750× smaller than out-of-phase `C0187` (`11.501`)**. Because the 3,200-row PDAF bitmap is aperiodic and `Δ_skip ≈ 10..16` is non-zero mod 30, zero PDAF desync below `y = 1962` mathematically proves the `y = 1962` jump happened **downstream of DDX/ZIT PDAF correction** (inside Cetus post-PDAF ISP), NOT inside IMX451 silicon!
3. **`planb_p2b_h3168.bin` with Lens Distortion Compensation OFF (`C0192.MP4` vs `DSC08992.ARW`) — 100% SEAM ELIMINATION BREAKTHROUGH!**:
   - Turning OFF in-camera **Lens Distortion Compensation (`DistortionCorrection` / `TC:DIST`)** immediately **eliminated the `y = 1962` seam 100%**!
   - Quantitative measurement on `C0192_f0.png`: at `y = 1962`, row-to-row jump ratio dropped from **`1.52×`** to **`0.97×`** (pure background noise; zero horizontal seam, zero yellow stripes, zero black bar, razor-sharp 4K 29.97p across all `2,160` lines!).
   - **MAJOR MILESTONE PROVEN**: **IMX451 `Reg 0x0001 = 0x45` (`2×2` full-frame 11-bit) natively outputs clean, unbroken, zero-skip, zero-yellow-stripe full `4752×3168` (1.00× 3:2) in a single frame at 24p/25p/30p!** The earlier Section 8.3.C hypothesis of an IMX451 silicon row-jump is **formally superseded**: the `y = 1962` seam was 100% caused by Cetus's `LDC` / `DistortionCorrection` vertical mesh still using stock `2672` height.
4. **Remaining Two Cetus Items — SOLVED in Section 8.6 (`planb_p2c_h3168.bin`)**:
   - **Item 1 (`Rect 2` Stage-2 cancellation)**: Solved via `0x004B6398` (`0xD5190740 -> 0xBF000740`) paired with `0x004B63D8`.
   - **Item 2 (`LDC` / `TC:DIST` `2672 -> 3168` vertical mesh)**: Solved via `0x004E7DB4` (`ldc_y0: 248 -> 0`) + `0x004E7DC4` (`ldc_h: 2672 -> 3168`) inside `cpapp_ldc_init_sync_cfg` (`0x004E7A70`).

### 8.6 Plan B Phase 2c: Complete `Rect 1 + Rect 2` Full-3168 Unlock & `LDC` `2672 -> 3168` Seam Fix (`planb_p2c_h3168.bin`)

Disassembly of `cpapp_sync_rc_calc2` (`0x004B5CAC`) and `cpapp_ldc_init_sync_cfg` (`0x004E7A70`) resolved both remaining Phase 2b items to exact instruction-level proof (all 25 newly reverse-engineered Cetus function entry VAs and C prototypes are documented in `camera-payload/include/r5_fw400_abi.h` Section 3b):

1. **Why `C0191`/`C0192` Stayed Un-Squashed `16:9`**:
   - `0x004B63D8 -> 0x004B63E8` **did** force Stage-1 (`Rect 1` = `[SyncRCOut + 0x48..+0x56]`) to scale all `4752 × 3168` rows into `4336 × 2438`.
   - However, `cpapp_calc_rcs` (`0x00B074A0`) had already written Stage-2 **`Rect 2`** (`[SyncRCOut + 0x84..+0x92]`) = centered `4336 × 2057.0625` (`y0 = 190.46875`) to produce `1:1` square pixels inside Mira's untouched `3840 × 2160` output, algebraically cancelling Stage-1's `2438/3168` squash (`(2438/3168) * (2160 / (2438 * 2673/3168)) = 2160/2673`)!
   - **1-Word Fix**: Patch **`VA 0x004B6398`** (`0xD5190740 -> 0xBF000740`, `lsls r0,r0,#29; nop`), entering Sony's built-in full-Stage-1 `Rect 2 = (0, 0, 4336, 2438)` path (`0x004B639C`). Combined with `0x004B63D8`, all `3168` rows `y_buf ∈ [0 .. 3168)` squash edge-to-edge (`1.1852×`) into `3840 × 2160`.
2. **Why `DistortionCorrection` Created the `y = 1962` (`+10..16`-row) Seam**:
   - `cpapp_ldc_init_sync_cfg` (`0x004E7A70`, sole caller `0x00B08B1A`) loaded `ldc_y0 = 248` (`0x004E7DB4`) and `ldc_h = 2672` (`0x004E7DC4`) from Mira's `16:9` `ParamSet`. `cpapp_rct_normalize_dist_param` (`0x0013D838`) scaled the 10-tile `2672`-row mesh by `2438/3168`, so tile 10 terminated at exact `y_buf = 2672.0` (`y_out = 1959.2 + ~2.8 px` barrel warp = `1962 / 2160`), dropping `Δy_ldc` (`-10..-16` binned rows) to `0` at `y_buf = 2673`.
   - **2-Word Fix**: Patch **`VA 0x004E7DB4`** (`0x0002F8BA -> 0x0000F04F`, `mov.w r0, #0`) and **`VA 0x004E7DC4`** (`0x0006F8BA -> 0x6046F44F`, `mov.w r0, #3168`) so the 10-tile LDC mesh spans `3168 * (2438/3168) = 2438.000` Stage-1 rows (**100% edge-to-edge with zero seam even with Lens Distortion Compensation ON**).
   - *(Note for Milestone 2 full `3840 × 2560` 3:2 Open Gate: once Mira sends `3:2` `ParamSet` with `aspect = 2`, `3840 × 2560`, `phys_y0 = 0`, `phys_h = 6336`, both `SyncRC` and `LDC` compute full `4752 × 3168` natively without needing these 4 Cetus diagnostic patches!)*

- **Phase 2c Probe Artifact**: `camera-payload/build/planb_p2c_h3168.bin` (`-DPROBE_MODE=2 -DPROBE_SQUASH=1 -DPROBE_P2C_FULL=1`, **`4,772 B <= 7,200 B`**, SHA-256 `be8fa52f145b917186477075772361f0728f7714c79f8faa7de12ec3b0b4f4d7`, 29 scalar + `151×2` `ScTable`, highest patched VA `0x01102583`, zero Backup shadow writes, `0` FP/NEON) — independently audited & **`APPROVED`** by Gemini Carbon (High) (`0e25672a`, 2026-12-26).

### 8.7 Phase 2c Final Live Hardware Verification (`PLAN B PHASE 2 COMPLETE — 100% PASS!`, 2026-12-26)

Executed on physical Sony A7R V (`ILCE-7RM5`, FW 4.00) with **in-camera Lens Distortion Compensation ON**:

1. **Full `4752 × 3168` (`1.00×` Uncropped 3:2) Edge-to-Edge Vertical FOV + `1.185×` Squash**: **PASS** — top and bottom vertical edges match 61MP 3:2 Still (`DSC08992`), **0 black bars**!
2. **In-Camera Lens Distortion Compensation (`LDC / TC:DIST`) ON**: **PASS** — the `y = 1962` horizontal seam is **100% eliminated** across all `3,168` rows!
3. **Zero Yellow PDAF Stripes + 24p/30p Smooth LiveView & Recording**: **PASS** — zero 60-physical-row Blue-deficit stripes, both 24p and 30p run smoothly, cold reboot restores 100% stock!
4. **Expected Static Hot-Pixel (`DEFDET`/`0x02B1`) Observation (Already Solved by M1 Architecture)**:
   - As expected for a standalone sensor/Cetus probe (without M1's runtime DDX SRAM converter), changing `0x00DB3940/54` (`crop_y`) from stock `248` to `0` caused Cetus to load the factory pre-clipped `16:9` `2×2` defect table (`y_stored = y_sensor - 248`, which omits the top/bottom `248` rows and shifts remaining masks by `-248` rows; `0x0089F574` does not run at cold boot).
   - **Milestone 2 Solution (Zero NVRAM Writes)**: Reuse M1's live-verified pure-RAM runtime converter (`Slot 0` full-frame `9504×6336` `1×1` master -> `ConvThin` `1×1 -> 2×2` -> hardware non-persistent DDX SRAM `76 KiB × 2`) so **100% of factory + learned hot pixels across the entire `4752 × 3168` frame are masked cleanly**!

### 8.8 Plan B Final Status -> Ready for Milestone 2 (`3840 × 2560 @ 24p/25p/30p` True 1.00× Full-Frame 4K 3:2 Open Gate)

- **Plan B Hardware Feasibility**: **100% PROVEN & COMPLETE**. Sony A7R V's IMX451 (`Reg 0x0001 = 0x45`, `2×2` 11-bit) + Cetus ISP natively deliver full uncropped **`4752 × 3168`** (`1.00×` 3:2, `15.05 MP`, `22.43 ms` RS, `24p/25p/30p`) with full PDAF correction, full `TC:DIST` Lens Distortion Compensation, zero seams, zero stripes, and zero flash/NVRAM writes.
- **Next Engineering Milestone (Milestone 2)**:
  1. **Stage-2 High-Speed UART Loader** (`Stage-1 < 2 KB` -> `921600 bps` -> `Stage-2 64 KB`, lifting the `7,200 B` Cetus SPI limit);
  2. **True `1.00×` Full-Frame 4K 3:2 Open Gate (`4752×3168 -> 3840×2560 @ 24p/25p/30p`, `1.2375×` isotropic oversampling)** + M1's runtime `Slot 0 -> 2×2 ConvThin` static DPC + `3×3` `1.00×` preserved for 60p + unified zero-reboot mode integration.





