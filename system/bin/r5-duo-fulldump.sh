#!/bin/sh
# SPDX-License-Identifier: MIT
# ==============================================================================
# Milk-V Duo One-Shot Complete Read-Only Camera Dump (Sony A7R V / CXD90057)
# ==============================================================================
# Dumps EVERY readable ROM / Flash / eMMC region on the camera in ONE single
# strictly read-only session (zero writes to camera eMMC/NOR):
#   1. Mira (CXD90057) Mask BootROM (48 KiB, incl. 0xFFFFB800 SecInfo)
#   2. Runtime-derived eMMC AES-256-XTS key (64 B + hex)
#   3. Cetus (CXD90058) Mask BootROM (48 KiB, incl. 0xFFFFB800 SecInfo)
#   4. Cetus OSPI-NOR Flash (full chip, e.g. 64 MiB)
#   5. eMMC hardware boot partitions boot0 (nflashaB0) & boot1 (nflashaB1)
#   6. Complete eMMC User Data Area raw lossless image (100% of nflasha1..30 +
#      SDM2 partition table, chunked in <= 512 MiB dual-hash verified blocks)
#   7. Darwin watchdog state, Cetus NOR JEDEC ID, full partition table
#   8. Passive stock cold-boot Multi UART log (115200 8N1) right after reboot
#
# Run from Milk-V Duo UART0 console (USB2) with Duo onboard Type-C UNPLUGGED
# and camera connected to carrier USB1 + Multi UART (camera powered ON).
# ==============================================================================

set -eu

CONF_DEFAULT="/etc/r5-duo.conf"
CONF_BOOT="/boot/r5-duo/r5-duo.conf"
CONF_SD="/mnt/sd/r5-duo/r5-duo.conf"
CONF_OVERRIDE=""
DRY_RUN=0
OUT_DIR=""
COLDBOOT_SEC=20
SKIP_COLDBOOT=0
SKIP_INJECT=0
MIN_FREE_KB=2457600  # 2400 MiB safety floor for full ~1.85 GiB dump

# Defaults (overridden by r5-duo.conf)
UART_DEV="/dev/ttyS2"
RESET_GPIO="375"
MULTI_EN_GPIO="373"
DUO_UART_BOOT_BIN="/opt/r5-duo/bin/duo_uart_boot"
R5_FASTBOOT_CLI_BIN="/opt/r5-duo/bin/r5_fastboot_cli"
DUO_USB_HOST_BIN="/opt/r5-duo/bin/duo-usb-host.sh"
DUO_LED_BIN="/opt/r5-duo/bin/duo-led.sh"
PAYLOAD_PATH="/mnt/sd/r5-duo/fastboot.bin"
BOOT_PAYLOAD_PATH="/boot/r5-duo/fastboot.bin"
SD_DATA_DIR="/mnt/sd/r5-duo"
UNLOCK_CODE=""
COLDBOOT_CAT_PID=""

log_msg() {
    printf '[r5-duo-fulldump] %s\n' "$*" >&2
}

usage() {
    cat <<'EOF'
Usage: r5-duo-fulldump.sh [options]
  --config <path>         Explicit config file override
  --out-dir <path>        Destination directory (default: /mnt/sd/r5-duo/full_dump_<ts>)
  --skip-inject           Camera is already in Fastboot 18d1:4ee0; skip UART inject
  --skip-coldboot         Skip passive 115200 UART cold-boot log capture after reboot
  --coldboot-sec <N>      Seconds to capture cold-boot UART log (default: 20)
  --dry-run               Print planned operations without touching hardware
  -h, --help              Show this help
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --config)
            [ $# -ge 2 ] || { log_msg "ERROR: --config requires a path"; exit 2; }
            CONF_OVERRIDE="$2"; shift 2 ;;
        --out-dir)
            [ $# -ge 2 ] || { log_msg "ERROR: --out-dir requires a path"; exit 2; }
            OUT_DIR="$2"; shift 2 ;;
        --skip-inject)
            SKIP_INJECT=1; shift ;;
        --skip-coldboot)
            SKIP_COLDBOOT=1; shift ;;
        --coldboot-sec)
            [ $# -ge 2 ] || { log_msg "ERROR: --coldboot-sec requires seconds"; exit 2; }
            COLDBOOT_SEC="$2"; shift 2 ;;
        --dry-run)
            DRY_RUN=1; shift ;;
        -h|--help)
            usage; exit 0 ;;
        *)
            log_msg "ERROR: Unknown argument: $1"; usage >&2; exit 2 ;;
    esac
done

case "$COLDBOOT_SEC" in
    ''|*[!0-9]*) log_msg "ERROR: --coldboot-sec must be an integer"; exit 2 ;;
esac

load_conf() {
    cfg="$1"
    [ -r "$cfg" ] || return 0
    tmp_cfg="/tmp/r5-fulldump-cfg.$$.sh"
    tr -d '\r' < "$cfg" > "$tmp_cfg"
    # shellcheck disable=SC1090
    . "$tmp_cfg"
    rm -f "$tmp_cfg"
}

if [ -n "$CONF_OVERRIDE" ]; then
    [ -r "$CONF_OVERRIDE" ] || { log_msg "ERROR: Config not readable: $CONF_OVERRIDE"; exit 1; }
    load_conf "$CONF_OVERRIDE"
else
    load_conf "$CONF_DEFAULT"
    load_conf "$CONF_SD"
    load_conf "$CONF_BOOT"
fi

case "$UART_DEV" in
    /dev/ttyS0) log_msg "ERROR: Refusing Debug UART0 console device ${UART_DEV}"; exit 1 ;;
esac
case "$MULTI_EN_GPIO" in
    ''|*[!0-9]*|496|497|508|509) log_msg "ERROR: Refusing unsafe MULTI_EN_GPIO=${MULTI_EN_GPIO}"; exit 1 ;;
esac

if [ -n "${R5_UNLOCK_CODE:-}" ] && [ -z "$UNLOCK_CODE" ]; then
    UNLOCK_CODE="$R5_UNLOCK_CODE"
fi

set_multi_en_low() {
    [ "$DRY_RUN" -eq 1 ] && return 0
    if [ -w "/sys/class/gpio/gpio${MULTI_EN_GPIO}/direction" ]; then
        echo low > "/sys/class/gpio/gpio${MULTI_EN_GPIO}/direction" 2>/dev/null || true
    fi
}

cleanup() {
    if [ -n "$COLDBOOT_CAT_PID" ] && kill -0 "$COLDBOOT_CAT_PID" 2>/dev/null; then
        kill "$COLDBOOT_CAT_PID" 2>/dev/null || true
        wait "$COLDBOOT_CAT_PID" 2>/dev/null || true
        COLDBOOT_CAT_PID=""
    fi
    set_multi_en_low
    rm -f "/tmp/r5-fulldump-cfg.$$.sh"
}
trap cleanup EXIT INT TERM

check_fastboot_usb() {
    for d in /sys/bus/usb/devices/*; do
        [ -r "${d}/idVendor" ] && [ -r "${d}/idProduct" ] || continue
        v="$(cat "${d}/idVendor" 2>/dev/null || true)"
        p="$(cat "${d}/idProduct" 2>/dev/null || true)"
        if [ "$v" = "18d1" ] && [ "$p" = "4ee0" ]; then
            return 0
        fi
    done
    return 1
}

wait_fastboot_usb() {
    secs="$1"
    i=0
    while [ "$i" -lt "$secs" ]; do
        if check_fastboot_usb; then
            return 0
        fi
        sleep 1
        i=$((i + 1))
    done
    return 1
}

record_verified_hash() {
    log_file="$1"
    fname="$2"
    line="$(grep '^VERIFIED_DUAL_HASH ' "$log_file" | tail -n 1 || true)"
    case "$line" in
        *'readback=ok'*) ;;
        *)
            log_msg "ERROR: Missing VERIFIED_DUAL_HASH readback=ok for ${fname}"
            return 1
            ;;
    esac
    s256="$(printf '%s\n' "$line" | sed -n 's/.*sha256=\([0-9a-fA-F]*\).*/\1/p')"
    s512="$(printf '%s\n' "$line" | sed -n 's/.*sha512=\([0-9a-fA-F]*\).*/\1/p')"
    if [ -z "$s256" ] || [ -z "$s512" ]; then
        log_msg "ERROR: Incomplete dual-hash line for ${fname}"
        return 1
    fi
    printf '%s  %s\n' "$s256" "$fname" >> "${OUT_DIR}/SHA256SUMS.txt"
    printf '%s  %s\n' "$s512" "$fname" >> "${OUT_DIR}/SHA512SUMS.txt"
    return 0
}

dump_one() {
    label="$1"
    fb_cmd="$2"
    fname="$3"
    optional="${4:-0}"
    dest="${OUT_DIR}/${fname}"
    logf="${OUT_DIR}/.${fname}.log"

    log_msg "Dumping ${label} -> ${fname} ..."
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] $R5_FASTBOOT_CLI_BIN --wait-ms 5000 \"$fb_cmd\" \"upload:${dest}\""
        return 0
    fi

    rc=0
    "$R5_FASTBOOT_CLI_BIN" --wait-ms 5000 "$fb_cmd" "upload:${dest}" > "$logf" 2>&1 || rc=$?
    if [ "$rc" -ne 0 ]; then
        if [ "$optional" -eq 1 ]; then
            log_msg "Note: optional ${label} not present / beyond end (rc=${rc}); skipping."
            rm -f "$dest" "$logf"
            return 0
        fi
        log_msg "ERROR: Failed dumping ${label} (rc=${rc}):"
        tail -n 12 "$logf" >&2 || true
        return "$rc"
    fi
    record_verified_hash "$logf" "$fname" || return 5
    rm -f "$logf"
    sz="$(wc -c < "$dest" | tr -d ' ')"
    log_msg "OK: ${fname} (${sz} bytes, dual-hash cold-readback verified)"
    return 0
}

if [ -z "$OUT_DIR" ]; then
    ts="$(date +%Y%m%d-%H%M%S 2>/dev/null || echo 00000000-000000)"
    OUT_DIR="${SD_DATA_DIR}/full_dump_${ts}"
fi

if [ "$DRY_RUN" -eq 1 ]; then
    log_msg "[dry-run] Target dir: ${OUT_DIR}"
    log_msg "[dry-run] Would stop S99z-r5-duo-bridge, check >= ${MIN_FREE_KB} KiB free, switch USB host, inject ${PAYLOAD_PATH}"
    log_msg "[dry-run] Would dump: darwin.txt, cetus.txt, partitions.txt, mira_bootrom.bin, emmc_xts_key.bin/.hex, cetus_bootrom.bin, cetus_ospi_nor.bin, emmc_boot0 (EXT_CSD exact), emmc_boot1 (EXT_CSD exact), full nflasha raw user area (<=512 MiB chunks)"
    log_msg "[dry-run] Would reboot camera and capture ${COLDBOOT_SEC}s cold-boot UART log"
    exit 0
fi

# 1. Stop background service so UART & USB are exclusively ours
if [ -x /etc/init.d/S99z-r5-duo-bridge ]; then
    /etc/init.d/S99z-r5-duo-bridge stop >/dev/null 2>&1 || true
fi
killall r5-duo-runner.sh duo_uart_boot r5_fastboot_cli 2>/dev/null || true
sleep 1
killall -9 r5-duo-runner.sh duo_uart_boot r5_fastboot_cli 2>/dev/null || true
sleep 1

# 2. Pre-flight space check (>= 2.4 GiB free)
mkdir -p "$SD_DATA_DIR"
free_kb="$(df -k "$SD_DATA_DIR" | awk 'NR==2 {print $4}')"
if [ -z "$free_kb" ] || [ "$free_kb" -lt "$MIN_FREE_KB" ]; then
    log_msg "ERROR: Need >= ${MIN_FREE_KB} KiB free on ${SD_DATA_DIR}, found ${free_kb:-0} KiB"
    exit 1
fi
log_msg "Storage OK: $((free_kb / 1024)) MiB free on ${SD_DATA_DIR}"

# 3. Ensure USB Host mode
"$DUO_USB_HOST_BIN" host
[ -x "$DUO_LED_BIN" ] && "$DUO_LED_BIN" fast >/dev/null 2>&1 || true

# 4. Boot camera into Fastboot (unless --skip-inject)
if [ "$SKIP_INJECT" -eq 0 ] && ! check_fastboot_usb; then
    if [ ! -r "$PAYLOAD_PATH" ] && [ -r "$BOOT_PAYLOAD_PATH" ]; then
        PAYLOAD_PATH="$BOOT_PAYLOAD_PATH"
    fi
    [ -r "$PAYLOAD_PATH" ] || { log_msg "ERROR: Missing payload: $PAYLOAD_PATH"; exit 1; }
    if [ -z "$UNLOCK_CODE" ]; then
        log_msg "ERROR: UNLOCK_CODE is empty in r5-duo.conf (required for A7R V BootROM)."
        exit 1
    fi
    log_msg "Injecting ${PAYLOAD_PATH} over ${UART_DEV}..."
    "$DUO_UART_BOOT_BIN" inject \
        --uart "$UART_DEV" \
        --reset-gpio "$RESET_GPIO" \
        --multi-en-gpio "$MULTI_EN_GPIO" \
        --unlock-code "$UNLOCK_CODE" \
        --transmit-start-ms 1200 \
        --ready-timeout-ms 5000 \
        --payload "$PAYLOAD_PATH"

    if ! wait_fastboot_usb 5; then
        log_msg "USB 18d1:4ee0 not yet visible; running duo-usb-host.sh reset-host..."
        "$DUO_USB_HOST_BIN" reset-host || true
        if ! wait_fastboot_usb 10; then
            log_msg "ERROR: Camera booted fastboot on UART but 18d1:4ee0 did not enumerate on USB1."
            exit 1
        fi
    fi
fi

mkdir -p "$OUT_DIR"
chmod 700 "$OUT_DIR"
: > "${OUT_DIR}/SHA256SUMS.txt"
: > "${OUT_DIR}/SHA512SUMS.txt"

# 5. Capture diagnostic metadata: Darwin WDT, Cetus/NOR ID, Partition Table
log_msg "Capturing Darwin WDT, Cetus NOR info, and Partition Table..."
"$R5_FASTBOOT_CLI_BIN" --wait-ms 5000 --check-darwin > "${OUT_DIR}/darwin.txt"
"$R5_FASTBOOT_CLI_BIN" --wait-ms 5000 "oem cetus" > "${OUT_DIR}/cetus.txt"
"$R5_FASTBOOT_CLI_BIN" --wait-ms 5000 "oem partition" > "${OUT_DIR}/partitions.txt"
cat "${OUT_DIR}/cetus.txt" >&2

# 6. Dump Mira BootROM (48 KiB) & Runtime eMMC XTS Key (64 B)
dump_one "Mira Mask BootROM (48 KiB)" "oem dumpbrom" "mira_bootrom.bin" 0
dump_one "eMMC AES-256-XTS Key (64 B)" "oem dumpkey" "emmc_xts_key.bin" 0
chmod 600 "${OUT_DIR}/emmc_xts_key.bin"
if command -v od >/dev/null 2>&1; then
    od -An -tx1 -v "${OUT_DIR}/emmc_xts_key.bin" | tr -d ' \n' > "${OUT_DIR}/emmc_xts_key.hex"
    printf '\n' >> "${OUT_DIR}/emmc_xts_key.hex"
    chmod 600 "${OUT_DIR}/emmc_xts_key.hex"
fi

# 7. Dump Cetus Mask BootROM (48 KiB) & Full Cetus OSPI-NOR Flash (e.g. 64 MiB)
dump_one "Cetus Mask BootROM (48 KiB)" "oem cetus dumpbrom" "cetus_bootrom.bin" 0
dump_one "Cetus OSPI-NOR Flash (full chip)" "oem cetus dumpnor" "cetus_ospi_nor.bin" 0

# 8. Dump eMMC Hardware Boot Partitions boot0 (nflashaB0) & boot1 (nflashaB1)
dump_one "eMMC boot0 (nflashaB0, exact EXT_CSD size)" "oem partition dump nflashaB0" "emmc_boot0.bin" 0
dump_one "eMMC boot1 (nflashaB1, exact EXT_CSD size)" "oem partition dump nflashaB1" "emmc_boot1.bin" 0

# 9. Dump 100% of eMMC User Data Area (nflasha) in <= 512 MiB (0x100000 sector) chunks
total_hex="$(awk '/INFO.*nflasha[[:space:]]/ && $2 == "nflasha" { print $4; exit } /^REPLY INFOnflasha / { print $4; exit }' "${OUT_DIR}/partitions.txt")"
if [ -z "$total_hex" ]; then
    # Fallback parser matching exact "REPLY INFOnflasha 00000000 00379000 raw"
    total_hex="$(sed -n 's/^REPLY INFOnflasha [0-9a-fA-F]* \([0-9a-fA-F]*\) .*/\1/p' "${OUT_DIR}/partitions.txt" | head -n 1)"
fi
if [ -z "$total_hex" ]; then
    log_msg "ERROR: Could not parse total nflasha sector count from partitions.txt"
    exit 1
fi

total_sec=$((0x${total_hex}))
chunk_sec=$((0x100000)) # 512 MiB per chunk (matches fastboot_srv.c max raw count)
log_msg "Full eMMC User Area: 0x${total_hex} sectors ($((total_sec / 2048)) MiB) -> chunked <= 512 MiB"

off_sec=0
part_idx=0
while [ "$off_sec" -lt "$total_sec" ]; do
    rem_sec=$((total_sec - off_sec))
    if [ "$rem_sec" -gt "$chunk_sec" ]; then
        cnt_sec="$chunk_sec"
    else
        cnt_sec="$rem_sec"
    fi
    off_hex="$(printf '%x' "$off_sec")"
    cnt_hex="$(printf '%x' "$cnt_sec")"
    fname="emmc_user_part${part_idx}_${off_hex}_${cnt_hex}.raw.bin"
    dump_one "eMMC user part ${part_idx} (LBA 0x${off_hex}, $((cnt_sec / 2048)) MiB)" \
        "oem partition dump nflasha ${off_hex} ${cnt_hex}" \
        "$fname" 0
    off_sec=$((off_sec + cnt_sec))
    part_idx=$((part_idx + 1))
done

# Also hash text metadata files
if command -v sha256sum >/dev/null 2>&1; then
    (cd "$OUT_DIR" && sha256sum darwin.txt cetus.txt partitions.txt >> SHA256SUMS.txt)
fi
if command -v sha512sum >/dev/null 2>&1; then
    (cd "$OUT_DIR" && sha512sum darwin.txt cetus.txt partitions.txt >> SHA512SUMS.txt)
fi
sync

# 10. Reboot camera & passively capture stock cold-boot Multi UART log (115200 8N1)
log_msg "All ROM / NOR / eMMC dumps COMPLETE! Rebooting camera..."
if [ "$SKIP_COLDBOOT" -eq 0 ] && [ "$COLDBOOT_SEC" -gt 0 ]; then
    stty -F "$UART_DEV" 115200 raw -echo -parenb -cstopb cs8 2>/dev/null || true
    if [ -w "/sys/class/gpio/gpio${MULTI_EN_GPIO}/direction" ]; then
        echo high > "/sys/class/gpio/gpio${MULTI_EN_GPIO}/direction" 2>/dev/null || true
    fi
    cat "$UART_DEV" > "${OUT_DIR}/coldboot_uart.log" 2>/dev/null &
    COLDBOOT_CAT_PID=$!
    "$R5_FASTBOOT_CLI_BIN" --wait-ms 5000 reboot >/dev/null 2>&1 || true
    log_msg "Passively capturing stock cold-boot UART log for ${COLDBOOT_SEC}s..."
    sleep "$COLDBOOT_SEC"
    kill "$COLDBOOT_CAT_PID" 2>/dev/null || true
    wait "$COLDBOOT_CAT_PID" 2>/dev/null || true
    COLDBOOT_CAT_PID=""
    set_multi_en_low
    if command -v sha256sum >/dev/null 2>&1; then
        (cd "$OUT_DIR" && sha256sum coldboot_uart.log >> SHA256SUMS.txt)
    fi
    if command -v sha512sum >/dev/null 2>&1; then
        (cd "$OUT_DIR" && sha512sum coldboot_uart.log >> SHA512SUMS.txt)
    fi
    sync
    cb_sz="$(wc -c < "${OUT_DIR}/coldboot_uart.log" | tr -d ' ')"
    log_msg "Captured coldboot_uart.log (${cb_sz} bytes)"
else
    "$R5_FASTBOOT_CLI_BIN" --wait-ms 5000 reboot >/dev/null 2>&1 || true
fi

[ -x "$DUO_LED_BIN" ] && "$DUO_LED_BIN" on >/dev/null 2>&1 || true
log_msg "=== FULL CAMERA DUMP COMPLETE: ${OUT_DIR} ==="
ls -lh "$OUT_DIR"
