#!/bin/sh
# SPDX-License-Identifier: MIT
# ==============================================================================
# Milk-V Duo Sony A7R V Bridge — Main Orchestrator (r5-duo-runner.sh)
# ==============================================================================
# Safety-first autostart & manual runner for Milk-V Duo (CV1800B / Duo 256M)
# Buildroot + BusyBox Linux.
#
# Operating modes (configured in /etc/r5-duo.conf or /mnt/sd/r5-duo/r5-duo.conf):
#   readonly (DEFAULT) : BootROM inject -> verify USB 18d1:4ee0 -> read-only
#                        dump of nflasha2 + partition table + BootROM + SHA-256
#                        manifest -> reboot camera -> LED solid ON.
#                        NEVER auto-flashes camera eMMC!
#   bridge             : Pinmux setup + stay in uart_boot 1 bridge mode
#                        (keeps RNDIS SSH unless BRIDGE_ENABLE_USB_HOST=1).
#   manual             : Pinmux + USB Host setup only, wait idle for SSH or
#                        GP7 button trigger.
#
# Supports both Python (/opt/r5-duo/python/r5_duo_workflow.py) AND a pure-C /
# POSIX shell fallback (/opt/r5-duo/bin/duo_uart_boot + r5_fastboot_cli) for
# minimal Milk-V Duo Buildroot images without Python installed.
# ==============================================================================

set -eu

SCRIPT_DIR="$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)"

DRY_RUN=0
ONCE_MODE=0
SKIP_BUTTON=0
CONFIG_OVERRIDE=""
MODE_OVERRIDE=""
BACKEND_OVERRIDE=""

# Defaults (overridden by /etc/r5-duo.conf and /mnt/sd/r5-duo/r5-duo.conf)
R5_MODE="readonly"
BUTTON_HELD_MODE="bridge"
MANUAL_BUTTON_TRIGGER="1"
BRIDGE_ENABLE_USB_HOST="0"
R5_BACKEND="c"

UART_DEV="/dev/ttyS2"
RESET_GPIO="375"
MODE_BUTTON_GPIO="374"
MODE_BUTTON_ACTIVE_LOW="1"
MULTI_EN_GPIO="373"

FASTBOOT_USB_VID="18d1"
FASTBOOT_USB_PID="4ee0"
FASTBOOT_WAIT_SEC="30"
POLL_INTERVAL_SEC="1"

R5_BIN_DIR="/opt/r5-duo/bin"
DUO_UART_BOOT_BIN="/opt/r5-duo/bin/duo_uart_boot"
R5_FASTBOOT_CLI_BIN="/opt/r5-duo/bin/r5_fastboot_cli"
R5_WORKFLOW_PY="/opt/r5-duo/python/r5_duo_workflow.py"
PYTHON_BIN="python3"

SD_DATA_DIR="/mnt/sd/r5-duo"
PAYLOAD_PATH="/mnt/sd/r5-duo/fastboot.bin"
BACKUP_ROOT="/mnt/sd/r5-duo/backups"
LOG_DIR="/mnt/sd/r5-duo/logs"
FALLBACK_LOG_DIR="/var/log/r5-duo"
RUN_DIR="/var/run/r5-duo"
LOCK_FILE="/var/run/r5-duo/runner.lock"

REBOOT_CAMERA_AFTER_BACKUP="1"
DUMP_BOOTROM="1"
DUMP_PARTITION="nflasha2"
MIN_FREE_KB="65536"
FREE_MARGIN_KB="16384"
BRIDGE_LISTEN_TCP="192.168.42.1:4800"
DUO_UART_BOOT_EXTRA_ARGS=""
R5_FASTBOOT_CLI_EXTRA_ARGS=""

LOG_FILE=""
LOCK_HELD=0
BRIDGE_PID=""

usage() {
    cat <<'EOF'
Usage: r5-duo-runner.sh [OPTIONS]

Options:
  --dry-run                Validate flow and print actions without touching hardware
  --config FILE            Load explicit configuration file
  --mode MODE              Override mode: readonly | bridge | manual
  --backend BACKEND        Override backend: auto | python | c
  --once                   Run a single pass (do not loop in manual mode)
  --daemon                 Run in service/daemon mode (default)
  --skip-button            Ignore GP7 hardware mode button state
  -h, --help               Show this help message
EOF
}

timestamp_utc() {
    date -u '+%Y-%m-%dT%H:%M:%SZ' 2>/dev/null || date '+%Y-%m-%d %H:%M:%S'
}

timestamp_slug() {
    date -u '+%Y%m%d-%H%M%S' 2>/dev/null || date '+%Y%m%d-%H%M%S'
}

log_msg() {
    line="[$(timestamp_utc)] [r5-duo-runner] $1"
    printf '%s\n' "$line"
    if [ -n "$LOG_FILE" ]; then
        printf '%s\n' "$line" >> "$LOG_FILE" 2>/dev/null || true
    fi
}

find_helper() {
    helper_name="$1"
    if [ -x "${SCRIPT_DIR}/${helper_name}" ]; then
        printf '%s' "${SCRIPT_DIR}/${helper_name}"
    elif [ -x "${R5_BIN_DIR}/${helper_name}" ]; then
        printf '%s' "${R5_BIN_DIR}/${helper_name}"
    else
        printf '%s' "${SCRIPT_DIR}/${helper_name}"
    fi
}

run_helper() {
    helper_bin="$1"
    shift
    if [ "$DRY_RUN" -eq 1 ]; then
        if [ -n "$CONFIG_OVERRIDE" ]; then
            "$helper_bin" --dry-run --config "$CONFIG_OVERRIDE" "$@"
        else
            "$helper_bin" --dry-run "$@"
        fi
    else
        if [ -n "$CONFIG_OVERRIDE" ]; then
            "$helper_bin" --config "$CONFIG_OVERRIDE" "$@"
        else
            "$helper_bin" "$@"
        fi
    fi
}

set_led() {
    pat="$1"
    led_bin="$(find_helper duo-led.sh)"
    if [ -x "$led_bin" ]; then
        run_helper "$led_bin" "$pat" || true
    else
        log_msg "WARN: duo-led.sh not executable at ${led_bin}; skipped LED '${pat}'"
    fi
}

set_multi_en() {
    state="$1"
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would set MULTI_EN (GPIO ${MULTI_EN_GPIO}) = ${state}"
        return 0
    fi
    gdir="/sys/class/gpio/gpio${MULTI_EN_GPIO}"
    if [ ! -d "$gdir" ] && [ -w /sys/class/gpio/export ]; then
        printf '%s' "$MULTI_EN_GPIO" > /sys/class/gpio/export 2>/dev/null || true
    fi
    if [ -w "${gdir}/direction" ] && [ -w "${gdir}/value" ]; then
        if [ "$state" = "0" ]; then
            if ! printf 'low' > "${gdir}/direction" 2>/dev/null; then
                printf 'out' > "${gdir}/direction" 2>/dev/null || true
                printf '0' > "${gdir}/value" 2>/dev/null || true
            fi
        else
            printf 'out' > "${gdir}/direction" 2>/dev/null || true
            printf '1' > "${gdir}/value" 2>/dev/null || true
        fi
        log_msg "MULTI_EN (GPIO ${MULTI_EN_GPIO}) -> ${state}"
    else
        log_msg "WARN: MULTI_EN sysfs GPIO ${MULTI_EN_GPIO} not writable"
    fi
}

load_config() {
    if [ -n "$CONFIG_OVERRIDE" ]; then
        if [ ! -r "$CONFIG_OVERRIDE" ]; then
            printf '[r5-duo-runner] ERROR: config file not readable: %s\n' "$CONFIG_OVERRIDE" >&2
            exit 2
        fi
        # shellcheck disable=SC1090
        . "$CONFIG_OVERRIDE"
    else
        if [ -r /etc/r5-duo.conf ]; then
            # shellcheck disable=SC1091
            . /etc/r5-duo.conf
        fi
        if [ -r "${SD_DATA_DIR}/r5-duo.conf" ]; then
            # shellcheck disable=SC1090
            . "${SD_DATA_DIR}/r5-duo.conf"
        fi
    fi

    if [ -n "$MODE_OVERRIDE" ]; then
        R5_MODE="$MODE_OVERRIDE"
    fi
    if [ -n "$BACKEND_OVERRIDE" ]; then
        R5_BACKEND="$BACKEND_OVERRIDE"
    fi
}

init_logging() {
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] persistent log directory target: ${LOG_DIR} (fallback: ${FALLBACK_LOG_DIR})"
        return 0
    fi

    chosen_dir=""
    if mkdir -p "$LOG_DIR" 2>/dev/null && [ -w "$LOG_DIR" ]; then
        chosen_dir="$LOG_DIR"
    elif mkdir -p "$FALLBACK_LOG_DIR" 2>/dev/null && [ -w "$FALLBACK_LOG_DIR" ]; then
        chosen_dir="$FALLBACK_LOG_DIR"
    elif mkdir -p /tmp/r5-duo/logs 2>/dev/null; then
        chosen_dir="/tmp/r5-duo/logs"
    fi

    if [ -n "$chosen_dir" ]; then
        LOG_FILE="${chosen_dir}/r5-duo-$(timestamp_slug).log"
        : > "$LOG_FILE" 2>/dev/null || LOG_FILE=""
        if [ -n "$LOG_FILE" ]; then
            ln -sf "$(basename "$LOG_FILE")" "${chosen_dir}/latest.log" 2>/dev/null || true
        fi
    fi
}

acquire_lock() {
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would acquire lockfile ${LOCK_FILE}"
        return 0
    fi

    mkdir -p "$RUN_DIR" 2>/dev/null || true
    if [ -f "$LOCK_FILE" ]; then
        old_pid="$(cat "$LOCK_FILE" 2>/dev/null || true)"
        if [ -n "$old_pid" ] && kill -0 "$old_pid" 2>/dev/null; then
            log_msg "ERROR: another r5-duo-runner instance is already running (pid ${old_pid})"
            exit 1
        fi
        rm -f "$LOCK_FILE"
    fi

    printf '%s\n' "$$" > "$LOCK_FILE"
    LOCK_HELD=1
}

cleanup() {
    if [ -n "$BRIDGE_PID" ] && kill -0 "$BRIDGE_PID" 2>/dev/null; then
        kill "$BRIDGE_PID" 2>/dev/null || true
        wait "$BRIDGE_PID" 2>/dev/null || true
        BRIDGE_PID=""
    fi
    if [ "$DRY_RUN" -eq 0 ]; then
        set_multi_en 0
    fi
    if [ "$LOCK_HELD" -eq 1 ]; then
        rm -f "$LOCK_FILE" 2>/dev/null || true
        LOCK_HELD=0
    fi
}

trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

validate_mode() {
    mode="$1"
    case "$mode" in
        readonly|bridge|manual)
            return 0
            ;;
        *)
            log_msg "ERROR: Unsupported or unsafe mode '${mode}'. Allowed modes: readonly, bridge, manual (auto-flashing is never allowed)."
            set_led error
            exit 2
            ;;
    esac
}

is_button_pressed() {
    if [ "$SKIP_BUTTON" -eq 1 ]; then
        return 1
    fi
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would sample GP7 button (GPIO ${MODE_BUTTON_GPIO}, active_low=${MODE_BUTTON_ACTIVE_LOW}); assuming open/HIGH"
        return 1
    fi

    vfile="/sys/class/gpio/gpio${MODE_BUTTON_GPIO}/value"
    if [ ! -r "$vfile" ]; then
        return 1
    fi

    val="$(cat "$vfile" 2>/dev/null | tr -d '\r\n')"
    if [ "$MODE_BUTTON_ACTIVE_LOW" = "1" ]; then
        [ "$val" = "0" ]
        return $?
    else
        [ "$val" = "1" ]
        return $?
    fi
}

check_fastboot_usb_present() {
    for dev in /sys/bus/usb/devices/*; do
        [ -d "$dev" ] || continue
        [ -r "${dev}/idVendor" ] || continue
        vid="$(cat "${dev}/idVendor" 2>/dev/null | tr -d '\r\n')"
        pid="$(cat "${dev}/idProduct" 2>/dev/null | tr -d '\r\n')"
        if [ "$vid" = "$FASTBOOT_USB_VID" ] && [ "$pid" = "$FASTBOOT_USB_PID" ]; then
            return 0
        fi
    done
    return 1
}

wait_for_fastboot_usb() {
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would wait up to ${FASTBOOT_WAIT_SEC}s for USB Fastboot ${FASTBOOT_USB_VID}:${FASTBOOT_USB_PID}"
        return 0
    fi

    elapsed=0
    log_msg "Waiting up to ${FASTBOOT_WAIT_SEC}s for camera USB Fastboot (${FASTBOOT_USB_VID}:${FASTBOOT_USB_PID})..."
    while [ "$elapsed" -lt "$FASTBOOT_WAIT_SEC" ]; do
        if check_fastboot_usb_present; then
            log_msg "Camera Fastboot USB device ${FASTBOOT_USB_VID}:${FASTBOOT_USB_PID} enumerated!"
            return 0
        fi
        sleep "$POLL_INTERVAL_SEC"
        elapsed=$((elapsed + POLL_INTERVAL_SEC))
    done

    log_msg "ERROR: Timed out waiting for camera Fastboot USB device (${FASTBOOT_USB_VID}:${FASTBOOT_USB_PID})."
    return 1
}

select_backend() {
    case "$R5_BACKEND" in
        python)
            printf 'python'
            ;;
        c)
            printf 'c'
            ;;
        auto)
            if command -v "$PYTHON_BIN" >/dev/null 2>&1 && [ -r "$R5_WORKFLOW_PY" ]; then
                printf 'python'
            else
                printf 'c'
            fi
            ;;
        *)
            log_msg "WARN: Unknown R5_BACKEND='${R5_BACKEND}'; defaulting to 'c'"
            printf 'c'
            ;;
    esac
}

verify_payload_exists() {
    if [ -s "$PAYLOAD_PATH" ]; then
        psize="$(wc -c < "$PAYLOAD_PATH" 2>/dev/null | tr -d ' ')"
        log_msg "Found user-supplied payload: ${PAYLOAD_PATH} (${psize} bytes)"
        return 0
    fi

    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] payload '${PAYLOAD_PATH}' not present on this host (on Milk-V Duo, missing payload sets LED 'error' triple-blink and aborts)"
        return 0
    fi

    log_msg "ERROR: Missing user-supplied camera payload: ${PAYLOAD_PATH}"
    log_msg "ACTION REQUIRED: Copy your own fastboot.bin onto the TF card at ${PAYLOAD_PATH} and reboot Milk-V Duo."
    log_msg "NOTE: fastboot.bin is never bundled with this repository."
    set_led error
    return 1
}

get_avail_kb() {
    target_dir="$1"
    df -Pk "$target_dir" 2>/dev/null | awk 'NR==2 { print $4 }'
}

hint_unallocated_sd_space() {
    if [ -r /sys/block/mmcblk0/size ] && \
       [ -r /sys/block/mmcblk0/mmcblk0p2/start ] && \
       [ -r /sys/block/mmcblk0/mmcblk0p2/size ]; then
        disk_sec="$(cat /sys/block/mmcblk0/size 2>/dev/null || printf '0')"
        p2_start="$(cat /sys/block/mmcblk0/mmcblk0p2/start 2>/dev/null || printf '0')"
        p2_size="$(cat /sys/block/mmcblk0/mmcblk0p2/size 2>/dev/null || printf '0')"
        gap_sec=$((disk_sec - p2_start - p2_size))
        if [ "$gap_sec" -ge 131072 ]; then
            gap_mib=$((gap_sec / 2048))
            log_msg "HINT: ${gap_mib} MiB of unallocated space detected on /dev/mmcblk0; run /opt/r5-duo/bin/duo-expand-rootfs.sh via SSH to expand /."
        fi
    fi
}

check_storage_free_kb() {
    target_dir="$1"
    need_kb="$2"
    label="$3"

    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would verify free space in ${target_dir} >= ${need_kb} KiB (${label})"
        return 0
    fi

    avail_kb="$(get_avail_kb "$target_dir")"
    case "$avail_kb" in
        ''|*[!0-9]*)
            log_msg "ERROR: Cannot determine available space for ${target_dir} (${label})"
            return 1
            ;;
    esac

    avail_mib=$((avail_kb / 1024))
    need_mib=$(((need_kb + 1023) / 1024))
    if [ "$avail_kb" -lt "$need_kb" ]; then
        log_msg "ERROR: Insufficient storage space in ${target_dir} (${label}): available=${avail_mib} MiB (${avail_kb} KiB), required>=${need_mib} MiB (${need_kb} KiB)."
        log_msg "POLICY: Existing backups are NEVER auto-deleted. Export/clean old files or expand rootfs."
        hint_unallocated_sd_space
        return 1
    fi

    log_msg "Storage check OK (${label}): ${avail_mib} MiB free >= ${need_mib} MiB required"
    return 0
}

parse_partition_kb_from_table() {
    part_file="$1"
    part_name="$2"
    sectors_hex="$(awk -v target="INFO${part_name}" '
        $1 == "REPLY" && $2 == target { print $4; exit }
        $1 == target { print $3; exit }
    ' "$part_file" 2>/dev/null || true)"
    case "$sectors_hex" in
        ''|*[!0-9a-fA-F]*)
            return 1
            ;;
    esac
    sectors_dec=$((0x${sectors_hex}))
    if [ "$sectors_dec" -le 0 ]; then
        return 1
    fi
    printf '%s' $(( (sectors_dec * 512 + 1023) / 1024 ))
    return 0
}

append_verified_dual_hash_from_log() {
    cli_log="$1"
    fname="$2"
    sha256_file="$3"
    sha512_file="$4"

    line="$(grep '^VERIFIED_DUAL_HASH ' "$cli_log" 2>/dev/null | tail -n 1 || true)"
    case "$line" in
        *'readback=ok'*)
            ;;
        *)
            log_msg "ERROR: Missing VERIFIED_DUAL_HASH readback=ok confirmation for ${fname} in ${cli_log}"
            return 1
            ;;
    esac

    h256="$(printf '%s\n' "$line" | sed -n 's/.*sha256=\([0-9a-fA-F]\{64\}\).*/\1/p')"
    h512="$(printf '%s\n' "$line" | sed -n 's/.*sha512=\([0-9a-fA-F]\{128\}\).*/\1/p')"
    if [ -z "$h256" ] || [ -z "$h512" ]; then
        log_msg "ERROR: Could not parse dual hashes for ${fname} from ${cli_log}"
        return 1
    fi

    printf '%s  %s\n' "$h256" "$fname" >> "$sha256_file" || return 1
    printf '%s  %s\n' "$h512" "$fname" >> "$sha512_file" || return 1
    log_msg "Dual-hash readback verified for ${fname}: sha256=${h256}"
    return 0
}

append_text_file_dual_hash() {
    out_dir="$1"
    fname="$2"
    sha256_file="$3"
    sha512_file="$4"

    fpath="${out_dir}/${fname}"
    [ -f "$fpath" ] || return 1

    if command -v sha256sum >/dev/null 2>&1 && command -v sha512sum >/dev/null 2>&1; then
        h256="$(sha256sum "$fpath" | awk '{print $1}')"
        h512="$(sha512sum "$fpath" | awk '{print $1}')"
    elif command -v openssl >/dev/null 2>&1; then
        h256="$(openssl dgst -sha256 "$fpath" | awk '{print $NF}')"
        h512="$(openssl dgst -sha512 "$fpath" | awk '{print $NF}')"
    else
        log_msg "ERROR: Neither sha256sum/sha512sum nor openssl available to hash ${fname}"
        return 1
    fi

    if [ -z "$h256" ] || [ -z "$h512" ]; then
        log_msg "ERROR: Empty dual-hash result for ${fname}"
        return 1
    fi

    printf '%s  %s\n' "$h256" "$fname" >> "$sha256_file" || return 1
    printf '%s  %s\n' "$h512" "$fname" >> "$sha512_file" || return 1
    return 0
}

run_readonly_python() {
    out_dir="$1"
    wait_ms=$((FASTBOOT_WAIT_SEC * 1000))
    log_msg "Executing readonly backup via Python workflow: ${R5_WORKFLOW_PY}"

    no_reboot_flag=""
    if [ "$REBOOT_CAMERA_AFTER_BACKUP" != "1" ]; then
        no_reboot_flag="--no-reboot"
    fi

    if [ "$DRY_RUN" -eq 1 ]; then
        set_multi_en 1
        log_msg "[dry-run] would run: ${PYTHON_BIN} ${R5_WORKFLOW_PY} backup --uart-bin ${DUO_UART_BOOT_BIN} --uart-dev ${UART_DEV} --payload ${PAYLOAD_PATH} --fastboot-bin ${R5_FASTBOOT_CLI_BIN} --out-dir ${out_dir} --wait-usb-ms ${wait_ms} ${no_reboot_flag}"
        set_multi_en 0
        return 0
    fi

    if ! command -v "$PYTHON_BIN" >/dev/null 2>&1; then
        log_msg "ERROR: Python binary '${PYTHON_BIN}' not found (set R5_BACKEND=c to use pure-C tools)"
        return 1
    fi
    if [ ! -r "$R5_WORKFLOW_PY" ]; then
        log_msg "ERROR: Python workflow script not found: ${R5_WORKFLOW_PY}"
        return 1
    fi

    set_multi_en 1
    py_rc=0
    # shellcheck disable=SC2086
    "$PYTHON_BIN" "$R5_WORKFLOW_PY" backup \
        --uart-bin "$DUO_UART_BOOT_BIN" \
        --uart-dev "$UART_DEV" \
        --payload "$PAYLOAD_PATH" \
        --fastboot-bin "$R5_FASTBOOT_CLI_BIN" \
        --out-dir "$out_dir" \
        --wait-usb-ms "$wait_ms" \
        $no_reboot_flag || py_rc=$?
    set_multi_en 0
    return "$py_rc"
}

run_readonly_pure_c() {
    out_dir="$1"
    wait_ms=$((FASTBOOT_WAIT_SEC * 1000))
    log_msg "Executing readonly backup via pure-C/POSIX fallback (${DUO_UART_BOOT_BIN} + ${R5_FASTBOOT_CLI_BIN})"

    if [ "$DRY_RUN" -eq 1 ]; then
        set_multi_en 1
        log_msg "[dry-run] step 1: ${DUO_UART_BOOT_BIN} inject --uart ${UART_DEV} --reset-gpio ${RESET_GPIO} --multi-en-gpio ${MULTI_EN_GPIO} --payload ${PAYLOAD_PATH} ${DUO_UART_BOOT_EXTRA_ARGS}"
        set_multi_en 0
        log_msg "[dry-run] step 2: wait for USB ${FASTBOOT_USB_VID}:${FASTBOOT_USB_PID} in /sys/bus/usb/devices/ and run ${R5_FASTBOOT_CLI_BIN} --wait-ms ${wait_ms} --check-darwin"
        log_msg "[dry-run] step 3: ${R5_FASTBOOT_CLI_BIN} \"oem partition\" > ${out_dir}/partitions.txt (and check exact partition size vs free space)"
        if [ "$DUMP_BOOTROM" = "1" ]; then
            log_msg "[dry-run] step 4: ${R5_FASTBOOT_CLI_BIN} \"oem dumpbrom\" \"upload:${out_dir}/bootrom.bin\" (atomic .part + wire/disk dual-hash SHA-256+SHA-512)"
        fi
        log_msg "[dry-run] step 5: ${R5_FASTBOOT_CLI_BIN} \"oem partition dump ${DUMP_PARTITION}\" \"upload:${out_dir}/${DUMP_PARTITION}.bin\" (atomic .part + wire/disk dual-hash SHA-256+SHA-512)"
        log_msg "[dry-run] step 6: write verified dual-hash manifests ${out_dir}/SHA256SUMS.txt and ${out_dir}/SHA512SUMS.txt"
        if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
            log_msg "[dry-run] step 7: ${R5_FASTBOOT_CLI_BIN} reboot"
        fi
        return 0
    fi

    if [ ! -x "$DUO_UART_BOOT_BIN" ]; then
        log_msg "ERROR: duo_uart_boot binary not found or not executable: ${DUO_UART_BOOT_BIN}"
        return 1
    fi
    if [ ! -x "$R5_FASTBOOT_CLI_BIN" ]; then
        log_msg "ERROR: r5_fastboot_cli binary not found or not executable: ${R5_FASTBOOT_CLI_BIN}"
        return 1
    fi

    mkdir -p "$out_dir" || return 1

    # Step 1: BootROM UART RAM injection (enable 1.8V level-shifter only during injection)
    # Note: Explicit `|| return` checks are required on every step because callers
    # invoke this function inside `if ! run_readonly_pure_c`, which disables `set -e`.
    log_msg "Step 1/6: Enabling MULTI_EN and injecting ${PAYLOAD_PATH} into camera RAM via ${UART_DEV}..."
    set_multi_en 1
    inj_rc=0
    # shellcheck disable=SC2086
    "$DUO_UART_BOOT_BIN" inject \
        --uart "$UART_DEV" \
        --reset-gpio "$RESET_GPIO" \
        --multi-en-gpio "$MULTI_EN_GPIO" \
        --payload "$PAYLOAD_PATH" \
        $DUO_UART_BOOT_EXTRA_ARGS || inj_rc=$?
    set_multi_en 0
    if [ "$inj_rc" -ne 0 ]; then
        return "$inj_rc"
    fi

    # Step 2: Confirm Fastboot USB enumeration (18d1:4ee0) and quiescent WDT
    log_msg "Step 2/6: Verifying camera USB Fastboot enumeration and darwin state..."
    wait_for_fastboot_usb || return 1
    # shellcheck disable=SC2086
    "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS --wait-ms "$wait_ms" --check-darwin > "${out_dir}/darwin.txt" || return 1

    # Step 3: Dump partition table and verify exact storage budget before dumping
    log_msg "Step 3/6: Dumping camera partition table -> ${out_dir}/partitions.txt"
    # shellcheck disable=SC2086
    "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS "oem partition" > "${out_dir}/partitions.txt" || return 1

    need_kb="$FREE_MARGIN_KB"
    if [ "$DUMP_BOOTROM" = "1" ]; then
        need_kb=$((need_kb + 64))
    fi
    if part_kb="$(parse_partition_kb_from_table "${out_dir}/partitions.txt" "$DUMP_PARTITION")"; then
        log_msg "Camera partition ${DUMP_PARTITION} exact size from SDM2 table: ${part_kb} KiB"
        need_kb=$((need_kb + part_kb))
    else
        log_msg "WARN: Could not parse ${DUMP_PARTITION} size from partitions.txt; relying on r5_fastboot_cli statvfs DATA-length guard"
    fi
    if ! check_storage_free_kb "$out_dir" "$need_kb" "exact dump budget (${DUMP_PARTITION})"; then
        if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
            log_msg "Rebooting camera cleanly before aborting due to low storage..."
            # shellcheck disable=SC2086
            "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || true
        fi
        return 1
    fi

    sha256_tmp="${out_dir}/SHA256SUMS.txt.tmp"
    sha512_tmp="${out_dir}/SHA512SUMS.txt.tmp"
    : > "$sha256_tmp" || return 1
    : > "$sha512_tmp" || return 1

    append_text_file_dual_hash "$out_dir" "darwin.txt" "$sha256_tmp" "$sha512_tmp" || return 1
    append_text_file_dual_hash "$out_dir" "partitions.txt" "$sha256_tmp" "$sha512_tmp" || return 1

    # Step 4: Dump BootROM (atomic .part + wire-vs-disk SHA-256 & SHA-512 readback inside r5_fastboot_cli)
    if [ "$DUMP_BOOTROM" = "1" ]; then
        log_msg "Step 4/6: Dumping camera BootROM -> ${out_dir}/bootrom.bin"
        # shellcheck disable=SC2086
        "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS "oem dumpbrom" "upload:${out_dir}/bootrom.bin" > "${out_dir}/dump_bootrom.log" || return 1
        if [ ! -s "${out_dir}/bootrom.bin" ]; then
            log_msg "ERROR: BootROM dump ${out_dir}/bootrom.bin is missing or empty!"
            return 1
        fi
        append_verified_dual_hash_from_log "${out_dir}/dump_bootrom.log" "bootrom.bin" "$sha256_tmp" "$sha512_tmp" || return 1
    else
        log_msg "Step 4/6: Skipping BootROM dump (DUMP_BOOTROM=${DUMP_BOOTROM})"
    fi

    # Step 5: Dump primary partition (atomic .part + wire-vs-disk SHA-256 & SHA-512 readback inside r5_fastboot_cli)
    log_msg "Step 5/6: Dumping partition ${DUMP_PARTITION} -> ${out_dir}/${DUMP_PARTITION}.bin"
    # shellcheck disable=SC2086
    "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS "oem partition dump ${DUMP_PARTITION}" "upload:${out_dir}/${DUMP_PARTITION}.bin" > "${out_dir}/dump_${DUMP_PARTITION}.log" || return 1

    if [ ! -s "${out_dir}/${DUMP_PARTITION}.bin" ]; then
        log_msg "ERROR: Partition dump ${out_dir}/${DUMP_PARTITION}.bin is missing or empty!"
        return 1
    fi
    append_verified_dual_hash_from_log "${out_dir}/dump_${DUMP_PARTITION}.log" "${DUMP_PARTITION}.bin" "$sha256_tmp" "$sha512_tmp" || return 1

    # Step 6: Commit verified dual-hash manifests atomically
    log_msg "Step 6/6: Finalizing dual-hash manifests -> ${out_dir}/SHA256SUMS.txt & SHA512SUMS.txt"
    mv "$sha256_tmp" "${out_dir}/SHA256SUMS.txt" || return 1
    mv "$sha512_tmp" "${out_dir}/SHA512SUMS.txt" || return 1

    if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
        log_msg "Rebooting camera cleanly via Fastboot..."
        # shellcheck disable=SC2086
        "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot || log_msg "WARN: fastboot reboot returned non-zero"
    fi

    sync 2>/dev/null || true
    log_msg "Read-only backup & dual-hash (SHA-256 + SHA-512) readback verification SUCCEEDED in ${out_dir}"
}

run_readonly_mode() {
    log_msg "=== Starting SAFE READ-ONLY BACKUP mode (no camera eMMC writes) ==="
    set_led slow

    # 1. Verify user-supplied fastboot.bin before switching USB or touching camera
    if ! verify_payload_exists; then
        return 1
    fi

    # 1b. Pre-flight storage check before switching USB or touching camera
    if [ "$DRY_RUN" -eq 0 ]; then
        if ! mkdir -p "$BACKUP_ROOT" 2>/dev/null; then
            log_msg "ERROR: Cannot create backup root ${BACKUP_ROOT} (check mount / free space)"
            set_led error
            return 1
        fi
    fi
    if ! check_storage_free_kb "$BACKUP_ROOT" "$MIN_FREE_KB" "pre-flight floor"; then
        set_led error
        return 1
    fi

    # 2. Switch Milk-V Duo USB to Host mode
    usb_bin="$(find_helper duo-usb-host.sh)"
    if ! run_helper "$usb_bin" host; then
        log_msg "ERROR: Failed to switch Milk-V Duo to USB Host mode."
        set_led error
        return 1
    fi

    # 3. Prepare timestamped backup directory
    out_dir="${BACKUP_ROOT}/$(timestamp_slug)"
    if [ "$DRY_RUN" -eq 0 ]; then
        if ! mkdir -p "$out_dir" 2>/dev/null; then
            log_msg "ERROR: Cannot create backup directory ${out_dir} (check TF card mount / free space)"
            set_led error
            return 1
        fi
    else
        log_msg "[dry-run] backup output directory would be: ${out_dir}"
    fi

    # 4. Run injection + read-only dump (fast LED blink while active)
    set_led fast
    backend="$(select_backend)"
    log_msg "Selected execution backend: ${backend} (configured R5_BACKEND=${R5_BACKEND})"

    if [ "$backend" = "python" ]; then
        if ! run_readonly_python "$out_dir"; then
            log_msg "ERROR: Python readonly backup workflow failed!"
            set_led error
            return 1
        fi
    else
        if ! run_readonly_pure_c "$out_dir"; then
            log_msg "ERROR: Pure-C readonly backup workflow failed!"
            set_led error
            return 1
        fi
    fi

    # 5. Solid ON LED indicates complete, verified read-only backup
    set_led on
    log_msg "=== Backup complete! LED is SOLID ON — safe to power off or unplug ==="
    return 0
}

run_bridge_mode() {
    log_msg "=== Starting UART BRIDGE mode (uart_boot 1) ==="
    if [ "$BRIDGE_ENABLE_USB_HOST" = "1" ]; then
        log_msg "BRIDGE_ENABLE_USB_HOST=1: switching USB to Host mode as requested"
        usb_bin="$(find_helper duo-usb-host.sh)"
        run_helper "$usb_bin" host || {
            log_msg "ERROR: Failed to enable USB Host in bridge mode"
            set_led error
            return 1
        }
    else
        log_msg "Leaving Milk-V Duo USB unchanged (RNDIS SSH remains available if active)"
    fi

    set_led double

    if [ "$DRY_RUN" -eq 1 ]; then
        set_multi_en 1
        log_msg "[dry-run] would start UART bridge: ${DUO_UART_BOOT_BIN} bridge --listen-tcp ${BRIDGE_LISTEN_TCP} --uart ${UART_DEV} --reset-gpio ${RESET_GPIO} --multi-en-gpio ${MULTI_EN_GPIO} ${DUO_UART_BOOT_EXTRA_ARGS}"
        set_multi_en 0
        return 0
    fi

    if [ ! -x "$DUO_UART_BOOT_BIN" ]; then
        log_msg "ERROR: duo_uart_boot binary not found or not executable: ${DUO_UART_BOOT_BIN}"
        set_led error
        return 1
    fi

    log_msg "Enabling MULTI_EN and launching ${DUO_UART_BOOT_BIN} bridge on ${BRIDGE_LISTEN_TCP} (UART ${UART_DEV}, RESET GPIO ${RESET_GPIO}, MULTI_EN GPIO ${MULTI_EN_GPIO})..."
    set_multi_en 1
    # Run as tracked child (not exec) so cleanup trap always restores MULTI_EN=0 on exit/stop.
    # shellcheck disable=SC2086
    "$DUO_UART_BOOT_BIN" bridge \
        --listen-tcp "$BRIDGE_LISTEN_TCP" \
        --uart "$UART_DEV" \
        --reset-gpio "$RESET_GPIO" \
        --multi-en-gpio "$MULTI_EN_GPIO" \
        $DUO_UART_BOOT_EXTRA_ARGS &
    BRIDGE_PID="$!"
    br_rc=0
    wait "$BRIDGE_PID" || br_rc=$?
    BRIDGE_PID=""
    set_multi_en 0
    return "$br_rc"
}

run_manual_mode() {
    log_msg "=== Starting MANUAL / WAIT mode (no auto-injection) ==="
    usb_bin="$(find_helper duo-usb-host.sh)"
    if ! run_helper "$usb_bin" host; then
        log_msg "WARN: USB Host switch failed in manual mode; continuing in idle state"
    fi

    set_led slow

    if [ "$DRY_RUN" -eq 1 ] || [ "$ONCE_MODE" -eq 1 ]; then
        log_msg "Manual mode initialization complete (dry-run=${DRY_RUN}, once=${ONCE_MODE})."
        return 0
    fi

    log_msg "Idle and waiting. Trigger a safe backup via SSH: r5-duo-runner.sh --once --mode readonly"
    if [ "$MANUAL_BUTTON_TRIGGER" = "1" ]; then
        log_msg "GP7 button trigger enabled: press GP7 (Pin 10) LOW to start a safe readonly backup."
    fi

    while :; do
        if [ "$MANUAL_BUTTON_TRIGGER" = "1" ] && is_button_pressed; then
            log_msg "GP7 button press detected in manual mode -> starting one-shot readonly backup"
            if run_readonly_mode; then
                log_msg "Button-triggered backup succeeded; keeping LED solid ON until next button press or reboot"
            else
                log_msg "Button-triggered backup failed; check logs in ${LOG_DIR}"
            fi
            # Wait for button release regardless of success/failure (prevents infinite retry on latching SW1)
            while is_button_pressed; do
                sleep "$POLL_INTERVAL_SEC"
            done
        fi
        sleep "$POLL_INTERVAL_SEC"
    done
}

# Parse CLI arguments
while [ "$#" -gt 0 ]; do
    case "$1" in
        --dry-run)
            DRY_RUN=1
            shift
            ;;
        --once)
            ONCE_MODE=1
            shift
            ;;
        --daemon)
            ONCE_MODE=0
            shift
            ;;
        --skip-button)
            SKIP_BUTTON=1
            shift
            ;;
        --config)
            if [ "$#" -lt 2 ]; then
                printf '[r5-duo-runner] ERROR: --config requires a path\n' >&2
                exit 2
            fi
            CONFIG_OVERRIDE="$2"
            shift 2
            ;;
        --mode)
            if [ "$#" -lt 2 ]; then
                printf '[r5-duo-runner] ERROR: --mode requires readonly|bridge|manual\n' >&2
                exit 2
            fi
            MODE_OVERRIDE="$2"
            shift 2
            ;;
        --backend)
            if [ "$#" -lt 2 ]; then
                printf '[r5-duo-runner] ERROR: --backend requires auto|python|c\n' >&2
                exit 2
            fi
            BACKEND_OVERRIDE="$2"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            printf '[r5-duo-runner] ERROR: unknown argument: %s\n' "$1" >&2
            usage
            exit 2
            ;;
    esac
done

load_config
init_logging
acquire_lock

log_msg "Milk-V Duo Sony A7R V bridge runner starting (configured mode='${R5_MODE}', backend='${R5_BACKEND}')"

# Step 1: Always configure pinmux first (guarantees GP6 RESET is Hi-Z input & GP12/GP13 untouched)
pinmux_bin="$(find_helper duo-pinmux-setup.sh)"
if ! run_helper "$pinmux_bin"; then
    log_msg "ERROR: Pinmux setup failed!"
    set_led error
    exit 1
fi

# Step 2: Check GP7 (Pin 10) boot mode override button (unless --mode was explicitly given)
effective_mode="$R5_MODE"
if [ -z "$MODE_OVERRIDE" ] && is_button_pressed; then
    log_msg "GP7 mode button held LOW at boot -> overriding mode '${effective_mode}' -> '${BUTTON_HELD_MODE}'"
    effective_mode="$BUTTON_HELD_MODE"
fi

validate_mode "$effective_mode"
log_msg "Effective mode: ${effective_mode}"

case "$effective_mode" in
    readonly)
        run_readonly_mode
        ;;
    bridge)
        run_bridge_mode
        ;;
    manual)
        run_manual_mode
        ;;
esac
