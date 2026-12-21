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
#                        dump of nflasha2 + partition table + BootROM + dual
#                        SHA-256/SHA-512 manifests -> reboot camera -> LED solid ON.
#                        NEVER auto-flashes camera eMMC!
#   opengate           : One-shot offline BootROM RAM injection of opengate_mvp1.bin
#                        (--no-wait-ready) over Multi UART, then exit cleanly.
#                        Zero USB Host / Fastboot dependency & zero flash writes.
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

# Defaults (overridden by /etc/r5-duo.conf, /mnt/sd/r5-duo/r5-duo.conf, /boot/r5-duo/r5-duo.conf)
R5_MODE="readonly"
ENABLE_MODE_BUTTON="1"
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
FASTBOOT_PROBE_SEC="6"
CAMERA_RETRY_SEC="4"
FASTBOOT_WAIT_SEC="30"
POLL_INTERVAL_SEC="1"

R5_BIN_DIR="/opt/r5-duo/bin"
DUO_UART_BOOT_BIN="/opt/r5-duo/bin/duo_uart_boot"
R5_FASTBOOT_CLI_BIN="/opt/r5-duo/bin/r5_fastboot_cli"
R5_WORKFLOW_PY="/opt/r5-duo/python/r5_duo_workflow.py"
PYTHON_BIN="python3"

SD_DATA_DIR="/mnt/sd/r5-duo"
BOOT_DATA_DIR="/boot/r5-duo"
PAYLOAD_PATH="/mnt/sd/r5-duo/fastboot.bin"
PAYLOAD_SHA256=""
UNLOCK_CODE=""
OPENGATE_PAYLOAD_PATH="/mnt/sd/r5-duo/opengate_mvp1.bin"
OPENGATE_PAYLOAD_SHA256=""
OPENGATE_WAIT_BUTTON="0"
OPENGATE_TRANSMIT_START_MS="700"
OPENGATE_RECORD_GAP_MS="5"
OPENGATE_READY_TIMEOUT_MS="500"
OPENGATE_LOG_OUT=""
BACKUP_ROOT="/mnt/sd/r5-duo/backups"
LOG_DIR="/mnt/sd/r5-duo/logs"
FALLBACK_LOG_DIR="/var/log/r5-duo"
RUN_DIR="/var/run/r5-duo"
LOCK_FILE="/var/run/r5-duo/runner.lock"

REBOOT_CAMERA_AFTER_BACKUP="1"
BACKUP_SCOPE="full"
CAPTURE_COLDBOOT_UART_SEC="20"
DUMP_BOOTROM="1"
DUMP_XTS_KEY="1"
DUMP_PARTITION="nflasha2"
AUTO_EXPAND_ROOTFS="1"
MIN_FREE_KB="65536"
FREE_MARGIN_KB="16384"
BRIDGE_LISTEN_TCP="192.168.42.1:4800"
DUO_UART_BOOT_EXTRA_ARGS=""
R5_FASTBOOT_CLI_EXTRA_ARGS=""

LOG_FILE=""
LOCK_HELD=0
BRIDGE_PID=""
COLDBOOT_CAT_PID=""

usage() {
    cat <<'EOF'
Usage: r5-duo-runner.sh [OPTIONS]

Options:
  --dry-run                Validate flow and print actions without touching hardware
  --config FILE            Load explicit configuration file
  --mode MODE              Override mode: readonly | opengate | bridge | manual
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
    case "$MULTI_EN_GPIO" in
        ''|*[!0-9]*|496|497|508|509)
            log_msg "ERROR: Refusing unsafe MULTI_EN_GPIO='${MULTI_EN_GPIO}' (non-numeric or reserved Debug UART0 console GPIO)"
            return 1
            ;;
    esac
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

source_conf_file() {
    _scf_path="$1"
    [ -r "$_scf_path" ] || return 0
    _scf_tmp="/tmp/.r5-duo-runner-conf.$$"
    if tr -d '\r' < "$_scf_path" > "$_scf_tmp" 2>/dev/null; then
        # shellcheck disable=SC1090
        . "$_scf_tmp"
        rm -f "$_scf_tmp" 2>/dev/null || true
    else
        rm -f "$_scf_tmp" 2>/dev/null || true
        # shellcheck disable=SC1090
        . "$_scf_path"
    fi
}

load_config() {
    if [ -n "$CONFIG_OVERRIDE" ]; then
        if [ ! -r "$CONFIG_OVERRIDE" ]; then
            printf '[r5-duo-runner] ERROR: config file not readable: %s\n' "$CONFIG_OVERRIDE" >&2
            exit 2
        fi
        source_conf_file "$CONFIG_OVERRIDE"
    else
        source_conf_file /etc/r5-duo.conf
        source_conf_file "${SD_DATA_DIR}/r5-duo.conf"
        source_conf_file "${BOOT_DATA_DIR}/r5-duo.conf"
    fi

    if [ -n "$MODE_OVERRIDE" ]; then
        R5_MODE="$MODE_OVERRIDE"
    fi
    if [ -n "$BACKEND_OVERRIDE" ]; then
        R5_BACKEND="$BACKEND_OVERRIDE"
    fi
}

allocate_unique_backup_dir() {
    base_root="$1"
    if [ "$DRY_RUN" -eq 1 ]; then
        printf '%s/seq_0001_%s' "$base_root" "$(timestamp_slug)"
        return 0
    fi
    mkdir -p "$base_root" 2>/dev/null || return 1
    slug="$(timestamp_slug)"
    max_seq=0
    for d in "${base_root}"/seq_*; do
        [ -d "$d" ] || continue
        bname="$(basename "$d")"
        snum="${bname#seq_}"
        snum="${snum%%_*}"
        case "$snum" in
            ''|*[!0-9]*) continue ;;
        esac
        # Strip leading zeros safely so POSIX arithmetic never interprets octal
        snum_dec="$(printf '%s' "$snum" | sed 's/^0*//')"
        [ -n "$snum_dec" ] || snum_dec=0
        if [ "$snum_dec" -gt "$max_seq" ]; then
            max_seq="$snum_dec"
        fi
    done
    seq=$((max_seq + 1))
    while [ "$seq" -le 99999 ]; do
        seq_str="$(printf '%04d' "$seq")"
        cand="${base_root}/seq_${seq_str}_${slug}"
        if mkdir "$cand" 2>/dev/null; then
            chmod 0700 "$cand" 2>/dev/null || true
            printf '%s' "$cand"
            return 0
        fi
        seq=$((seq + 1))
    done
    return 1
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
        slug="$(timestamp_slug)"
        seq=1
        while [ "$seq" -le 9999 ]; do
            cand="${chosen_dir}/r5-duo-$(printf '%04d' "$seq")-${slug}.log"
            if [ ! -e "$cand" ]; then
                LOG_FILE="$cand"
                break
            fi
            seq=$((seq + 1))
        done
        if [ -n "$LOG_FILE" ]; then
            : > "$LOG_FILE" 2>/dev/null || LOG_FILE=""
        fi
        if [ -n "$LOG_FILE" ]; then
            ln -sf "$(basename "$LOG_FILE")" "${chosen_dir}/latest.log" 2>/dev/null || true
        fi
    fi
}

pid_is_runner() {
    p="$1"
    [ -n "$p" ] || return 1
    case "$p" in
        ''|*[!0-9]*) return 1 ;;
    esac
    kill -0 "$p" 2>/dev/null || return 1
    if [ -r "/proc/${p}/cmdline" ]; then
        tr '\0' ' ' < "/proc/${p}/cmdline" 2>/dev/null | grep -q 'r5-duo-runner' || return 1
    fi
    return 0
}

acquire_lock() {
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would acquire atomic lock ${LOCK_FILE}.d"
        return 0
    fi

    mkdir -p "$RUN_DIR" 2>/dev/null || true
    lock_dir="${LOCK_FILE}.d"
    if ! mkdir "$lock_dir" 2>/dev/null; then
        old_pid="$(cat "$LOCK_FILE" 2>/dev/null || true)"
        if pid_is_runner "$old_pid"; then
            log_msg "ERROR: another r5-duo-runner instance is already running (pid ${old_pid})"
            exit 1
        fi
        rm -f "$LOCK_FILE" 2>/dev/null || true
        rmdir "$lock_dir" 2>/dev/null || true
        if ! mkdir "$lock_dir" 2>/dev/null; then
            log_msg "ERROR: another r5-duo-runner instance acquired lock concurrently"
            exit 1
        fi
    fi

    printf '%s\n' "$$" > "$LOCK_FILE"
    LOCK_HELD=1
}

cleanup() {
    if [ -n "$COLDBOOT_CAT_PID" ] && kill -0 "$COLDBOOT_CAT_PID" 2>/dev/null; then
        kill "$COLDBOOT_CAT_PID" 2>/dev/null || true
        wait "$COLDBOOT_CAT_PID" 2>/dev/null || true
        COLDBOOT_CAT_PID=""
    fi
    if [ -n "$BRIDGE_PID" ] && kill -0 "$BRIDGE_PID" 2>/dev/null; then
        kill "$BRIDGE_PID" 2>/dev/null || true
        wait "$BRIDGE_PID" 2>/dev/null || true
        BRIDGE_PID=""
    fi
    if [ "$DRY_RUN" -eq 0 ]; then
        set_multi_en 0 || true
    fi
    if [ "$LOCK_HELD" -eq 1 ]; then
        rm -f "$LOCK_FILE" 2>/dev/null || true
        rmdir "${LOCK_FILE}.d" 2>/dev/null || true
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
        readonly|opengate|bridge|manual)
            return 0
            ;;
        *)
            log_msg "ERROR: Unsupported or unsafe mode '${mode}'. Allowed modes: readonly, opengate, bridge, manual (auto-flashing is never allowed)."
            set_led error
            exit 2
            ;;
    esac
}

is_button_pressed() {
    if [ "$SKIP_BUTTON" -eq 1 ] || [ "$ENABLE_MODE_BUTTON" != "1" ]; then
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
    wait_limit="${1:-$FASTBOOT_WAIT_SEC}"
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would wait up to ${wait_limit}s for USB Fastboot ${FASTBOOT_USB_VID}:${FASTBOOT_USB_PID}"
        return 0
    fi

    elapsed=0
    log_msg "Waiting up to ${wait_limit}s for camera USB Fastboot (${FASTBOOT_USB_VID}:${FASTBOOT_USB_PID})..."
    while [ "$elapsed" -lt "$wait_limit" ]; do
        if check_fastboot_usb_present; then
            log_msg "Camera Fastboot USB device ${FASTBOOT_USB_VID}:${FASTBOOT_USB_PID} enumerated!"
            return 0
        fi
        sleep "$POLL_INTERVAL_SEC"
        elapsed=$((elapsed + POLL_INTERVAL_SEC))
    done

    return 1
}

write_last_status() {
    st_code="$1"
    st_led="$2"
    st_msg="$3"
    st_dir="${4:-}"
    if [ "$DRY_RUN" -eq 1 ]; then
        return 0
    fi
    mkdir -p "$SD_DATA_DIR" 2>/dev/null || return 0
    avail_kb="$(get_avail_kb "$SD_DATA_DIR" 2>/dev/null || printf '0')"
    avail_mib=0
    case "$avail_kb" in
        ''|*[!0-9]*) ;;
        *) avail_mib=$((avail_kb / 1024)) ;;
    esac
    st_tmp="${SD_DATA_DIR}/LAST_STATUS.txt.tmp"
    {
        printf 'TIMESTAMP=%s\n' "$(timestamp_utc)"
        printf 'STATE=%s\n' "$st_code"
        printf 'LED=%s\n' "$st_led"
        printf 'FREE_MIB=%s\n' "$avail_mib"
        printf 'DETAIL=%s\n' "$st_msg"
        if [ -n "$st_dir" ]; then
            printf 'BACKUP_DIR=%s\n' "$st_dir"
        fi
    } > "$st_tmp" 2>/dev/null && mv "$st_tmp" "${SD_DATA_DIR}/LAST_STATUS.txt" 2>/dev/null || rm -f "$st_tmp" 2>/dev/null || true

    # Mirror status to FAT32 /boot/r5-duo/LAST_STATUS.txt so macOS/Windows users can read it directly
    if [ -d /boot ] && [ -w /boot ]; then
        if mkdir -p "$BOOT_DATA_DIR" 2>/dev/null && [ -r "${SD_DATA_DIR}/LAST_STATUS.txt" ]; then
            cp "${SD_DATA_DIR}/LAST_STATUS.txt" "${BOOT_DATA_DIR}/LAST_STATUS.txt.tmp" 2>/dev/null && \
                mv "${BOOT_DATA_DIR}/LAST_STATUS.txt.tmp" "${BOOT_DATA_DIR}/LAST_STATUS.txt" 2>/dev/null || \
                rm -f "${BOOT_DATA_DIR}/LAST_STATUS.txt.tmp" 2>/dev/null || true
        fi
    fi
}

select_backend() {
    if [ "$BACKUP_SCOPE" = "full" ] && [ "$R5_BACKEND" != "c" ]; then
        log_msg "INFO: BACKUP_SCOPE=full requires pure-C backend (using 'c' instead of '${R5_BACKEND}')" >&2
        printf 'c'
        return 0
    fi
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

validate_unlock_code() {
    _vuc_status="${1:-err_payload}"
    _vuc_require="${2:-0}"
    if [ -z "$UNLOCK_CODE" ]; then
        if [ "$_vuc_require" = "1" ]; then
            log_msg "ERROR: UNLOCK_CODE is empty (required in '${R5_MODE}' mode; set UNLOCK_CODE in /boot/r5-duo/r5-duo.conf or /mnt/sd/r5-duo/r5-duo.conf)"
            write_last_status "$_vuc_status" "err-payload" "Missing UNLOCK_CODE"
            set_led err-payload
            return 1
        fi
        return 0
    fi
    case "$UNLOCK_CODE" in
        0[xX][0-9a-fA-F]*)
            hex_part="${UNLOCK_CODE#??}"
            case "$hex_part" in
                ''|*[!0-9a-fA-F]*)
                    log_msg "ERROR: Invalid UNLOCK_CODE='${UNLOCK_CODE}' (expected 32-bit hex e.g. 0x12345678 or decimal)"
                    write_last_status "$_vuc_status" "err-payload" "Invalid UNLOCK_CODE format"
                    set_led err-payload
                    return 1
                    ;;
            esac
            if [ "${#hex_part}" -gt 8 ]; then
                log_msg "ERROR: UNLOCK_CODE='${UNLOCK_CODE}' exceeds 32-bit width"
                write_last_status "$_vuc_status" "err-payload" "Invalid UNLOCK_CODE width"
                set_led err-payload
                return 1
            fi
            ;;
        *[!0-9]*)
            log_msg "ERROR: Invalid UNLOCK_CODE='${UNLOCK_CODE}' (expected 32-bit hex e.g. 0x12345678 or decimal)"
            write_last_status "$_vuc_status" "err-payload" "Invalid UNLOCK_CODE format"
            set_led err-payload
            return 1
            ;;
        *)
            if [ "${#UNLOCK_CODE}" -gt 10 ]; then
                log_msg "ERROR: UNLOCK_CODE='${UNLOCK_CODE}' exceeds 32-bit range"
                write_last_status "$_vuc_status" "err-payload" "Invalid UNLOCK_CODE range"
                set_led err-payload
                return 1
            fi
            ;;
    esac
    return 0
}

verify_payload_exists() {
    # Normalize & validate optional PAYLOAD_SHA256 pin before checking files
    if [ -n "$PAYLOAD_SHA256" ]; then
        PAYLOAD_SHA256="$(printf '%s' "$PAYLOAD_SHA256" | tr 'A-F' 'a-f')"
        case "$PAYLOAD_SHA256" in
            *[!0-9a-f]*)
                log_msg "ERROR: Invalid PAYLOAD_SHA256='${PAYLOAD_SHA256}' (must be 64 hex chars)"
                write_last_status "err_payload" "err-payload" "Invalid PAYLOAD_SHA256 format"
                set_led err-payload
                return 1
                ;;
        esac
        if [ "${#PAYLOAD_SHA256}" -ne 64 ]; then
            log_msg "ERROR: Invalid PAYLOAD_SHA256 length (${#PAYLOAD_SHA256}, expected 64 hex chars)"
            write_last_status "err_payload" "err-payload" "Invalid PAYLOAD_SHA256 length"
            set_led err-payload
            return 1
        fi
    fi

    if ! validate_unlock_code; then
        return 1
    fi

    # Automatically fall back to FAT32 /boot/r5-duo/fastboot.bin if primary path is absent
    if [ ! -s "$PAYLOAD_PATH" ] && [ -s "${BOOT_DATA_DIR}/fastboot.bin" ]; then
        PAYLOAD_PATH="${BOOT_DATA_DIR}/fastboot.bin"
        log_msg "Using payload from FAT32 boot partition: ${PAYLOAD_PATH}"
    fi

    if [ -s "$PAYLOAD_PATH" ]; then
        psize="$(wc -c < "$PAYLOAD_PATH" 2>/dev/null | tr -d ' ')"
        log_msg "Found user-supplied payload: ${PAYLOAD_PATH} (${psize} bytes)"
        if [ -n "$PAYLOAD_SHA256" ] && [ "$DRY_RUN" -eq 0 ]; then
            actual_sha=""
            if command -v sha256sum >/dev/null 2>&1; then
                actual_sha="$(sha256sum "$PAYLOAD_PATH" | awk '{print $1}' | tr 'A-F' 'a-f')"
            elif command -v openssl >/dev/null 2>&1; then
                actual_sha="$(openssl dgst -sha256 "$PAYLOAD_PATH" | awk '{print $NF}' | tr 'A-F' 'a-f')"
            fi
            if [ -z "$actual_sha" ] || [ "$actual_sha" != "$PAYLOAD_SHA256" ]; then
                log_msg "ERROR: fastboot.bin SHA-256 mismatch (expected=${PAYLOAD_SHA256}, actual=${actual_sha})"
                write_last_status "err_payload" "err-payload" "fastboot.bin SHA-256 mismatch"
                set_led err-payload
                return 1
            fi
            log_msg "Verified payload SHA-256: ${actual_sha}"
        fi
        return 0
    fi

    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] payload '${PAYLOAD_PATH}' (and '${BOOT_DATA_DIR}/fastboot.bin') not present on host (on Milk-V Duo, missing payload sets LED 'err-payload' 3-blink and aborts)"
        return 0
    fi

    log_msg "ERROR: Missing user-supplied camera payload: ${PAYLOAD_PATH} (also checked ${BOOT_DATA_DIR}/fastboot.bin)"
    log_msg "NOTE: Copy fastboot.bin onto ${PAYLOAD_PATH} or ${BOOT_DATA_DIR}/fastboot.bin; LED=err-payload (3 blinks)."
    write_last_status "err_payload" "err-payload" "Missing fastboot.bin"
    set_led err-payload
    return 1
}

get_avail_kb() {
    target_dir="$1"
    df -Pk "$target_dir" 2>/dev/null | awk 'NR==2 { print $4 }'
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
        log_msg "POLICY: Existing backups are NEVER auto-deleted."
        return 1
    fi

    log_msg "Storage check OK (${label}): ${avail_mib} MiB free >= ${need_mib} MiB required"
    return 0
}

parse_partition_geom_from_table() {
    part_file="$1"
    part_name="$2"
    awk -v target="INFO${part_name}" '
        $1 == "REPLY" && $2 == target { print $3, $4, $5; exit }
        $1 == target { print $2, $3, $4; exit }
    ' "$part_file" 2>/dev/null || true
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
    printf '%s' $(( (sectors_dec + 1) / 2 ))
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
    skip_uart="${2:-0}"
    wait_ms=$((FASTBOOT_WAIT_SEC * 1000))
    log_msg "Executing readonly backup via Python workflow: ${R5_WORKFLOW_PY}"

    set -- backup \
        --uart-bin "$DUO_UART_BOOT_BIN" \
        --uart-dev "$UART_DEV" \
        --payload "$PAYLOAD_PATH" \
        --fastboot-bin "$R5_FASTBOOT_CLI_BIN" \
        --out-dir "$out_dir" \
        --wait-usb-ms "$wait_ms"
    if [ -n "$UNLOCK_CODE" ]; then
        set -- "$@" --unlock-code "$UNLOCK_CODE"
    fi
    if [ "$skip_uart" = "1" ]; then
        set -- "$@" --skip-uart-inject
    fi
    if [ "$REBOOT_CAMERA_AFTER_BACKUP" != "1" ]; then
        set -- "$@" --no-reboot
    fi

    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would run: ${PYTHON_BIN} ${R5_WORKFLOW_PY} $*"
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

    # r5_duo_workflow.py creates out_dir with exist_ok=False; remove pre-allocated empty dir first
    rmdir "$out_dir" 2>/dev/null || true

    py_rc=0
    "$PYTHON_BIN" "$R5_WORKFLOW_PY" "$@" || py_rc=$?
    return "$py_rc"
}

LAST_DUMP_ERR=""

capture_last_err_line() {
    logf="$1"
    if [ -r "$logf" ]; then
        LAST_DUMP_ERR="$(tail -n 3 "$logf" 2>/dev/null | tr '\n' ' ' | sed 's/[[:space:]]*$//')"
        if [ -n "$LOG_FILE" ]; then
            cat "$logf" >> "$LOG_FILE" 2>/dev/null || true
        fi
    fi
}

dump_fastboot_artifact() {
    # Dump a single read-only Fastboot artifact with dual-hash cold readback verification.
    # Args: out_dir label fb_cmd fname log_name sha256_tmp sha512_tmp [optional=0|1]
    _od="$1"
    _lbl="$2"
    _cmd="$3"
    _fn="$4"
    _lg="$5"
    _s256="$6"
    _s512="$7"
    _opt="${8:-0}"

    log_msg "Dumping ${_lbl} -> ${_od}/${_fn}"
    cli_rc=0
    # shellcheck disable=SC2086
    "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS "$_cmd" "upload:${_od}/${_fn}" > "${_od}/${_lg}" 2>&1 || cli_rc=$?
    if [ "$cli_rc" -ne 0 ]; then
        if [ "$_opt" = "1" ] && [ "$cli_rc" -ne 7 ]; then
            log_msg "Note: optional ${_lbl} not present / beyond partition end (rc=${cli_rc}); skipping."
            rm -f "${_od}/${_fn}" "${_od}/${_lg}"
            return 0
        fi
        capture_last_err_line "${_od}/${_lg}"
        if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
            # shellcheck disable=SC2086
            "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || true
        fi
        [ "$cli_rc" -eq 7 ] && return 4
        return 5
    fi
    append_verified_dual_hash_from_log "${_od}/${_lg}" "$_fn" "$_s256" "$_s512" || return 5
    return 0
}

run_readonly_pure_c_dump() {
    # Stage B: Camera Fastboot 18d1:4ee0 is already enumerated on USB1.
    # Return codes: 0 = verified success, 4 = out of space (err-space), 5 = I/O or hash failure (err-io)
    out_dir="$1"
    wait_ms=$((FASTBOOT_WAIT_SEC * 1000))
    LAST_DUMP_ERR=""
    case "$BACKUP_SCOPE" in
        full|minimal) ;;
        *)
            LAST_DUMP_ERR="Invalid BACKUP_SCOPE='${BACKUP_SCOPE}' (expected full or minimal)"
            log_msg "ERROR: ${LAST_DUMP_ERR}"
            return 5
            ;;
    esac
    case "$CAPTURE_COLDBOOT_UART_SEC" in
        ''|*[!0-9]*) CAPTURE_COLDBOOT_UART_SEC="0" ;;
    esac
    log_msg "Camera Fastboot active -> starting read-only dump (scope=${BACKUP_SCOPE}) & dual-hash verification in ${out_dir}"

    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] step 2: ${R5_FASTBOOT_CLI_BIN} --wait-ms ${wait_ms} --check-darwin > ${out_dir}/darwin.txt 2>&1"
        log_msg "[dry-run] step 3: ${R5_FASTBOOT_CLI_BIN} \"oem partition\" > ${out_dir}/partitions.txt 2>&1 (and check exact partition size vs free space)"
        log_msg "[dry-run] step 3b: ${R5_FASTBOOT_CLI_BIN} \"oem partition dump nflasha 0x0 0x4\" \"upload:${out_dir}/sdm2_partition_table.raw.bin\" (atomic .part + wire/disk dual-hash)"
        if [ "$DUMP_BOOTROM" = "1" ]; then
            log_msg "[dry-run] step 4: ${R5_FASTBOOT_CLI_BIN} \"oem dumpbrom\" \"upload:${out_dir}/bootrom.bin\" (atomic .part + wire/disk dual-hash SHA-256+SHA-512)"
        fi
        if [ "$DUMP_XTS_KEY" = "1" ]; then
            log_msg "[dry-run] step 4b: ${R5_FASTBOOT_CLI_BIN} \"oem dumpkey\" \"upload:${out_dir}/emmc_xts_key.bin\" (+ 0600 emmc_xts_key.hex, wire/disk dual-hash SHA-256+SHA-512)"
        fi
        log_msg "[dry-run] step 5: ${R5_FASTBOOT_CLI_BIN} \"oem partition dump ${DUMP_PARTITION}\" \"upload:${out_dir}/${DUMP_PARTITION}.bin\" (+ FAT 0x55AA check + raw ${DUMP_PARTITION}.raw.bin)"
        if [ "$BACKUP_SCOPE" = "full" ]; then
            log_msg "[dry-run] step 5c (full): oem cetus + oem cetus dumpbrom -> cetus_bootrom.bin + oem cetus dumpnor -> cetus_ospi_nor.bin"
            log_msg "[dry-run] step 5d (full): oem partition dump nflashaB0/nflashaB1 -> emmc_boot0.bin/emmc_boot1.bin + complete raw nflasha user area (<=512 MiB chunks)"
        fi
        log_msg "[dry-run] step 6: write verified dual-hash manifests ${out_dir}/SHA256SUMS.txt and ${out_dir}/SHA512SUMS.txt"
        if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
            log_msg "[dry-run] step 7: ${R5_FASTBOOT_CLI_BIN} reboot (+ ${CAPTURE_COLDBOOT_UART_SEC}s passive coldboot_uart.log when scope=full)"
        fi
        return 0
    fi

    # Step 2: Confirm quiescent darwin WDT (capture stderr persistently)
    log_msg "Step 2/6: Checking camera darwin watchdog state..."
    # shellcheck disable=SC2086
    if ! "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS --wait-ms "$wait_ms" --check-darwin > "${out_dir}/darwin.txt" 2>&1; then
        capture_last_err_line "${out_dir}/darwin.txt"
        if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
            "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || true
        fi
        return 5
    fi

    # Step 3: Dump partition table and verify exact storage budget before dumping
    log_msg "Step 3/6: Dumping camera partition table -> ${out_dir}/partitions.txt"
    # shellcheck disable=SC2086
    if ! "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS "oem partition" > "${out_dir}/partitions.txt" 2>&1; then
        capture_last_err_line "${out_dir}/partitions.txt"
        if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
            "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || true
        fi
        return 5
    fi

    need_kb=$((FREE_MARGIN_KB + 64))
    if [ "$DUMP_BOOTROM" = "1" ]; then
        need_kb=$((need_kb + 64))
    fi
    if part_kb="$(parse_partition_kb_from_table "${out_dir}/partitions.txt" "$DUMP_PARTITION")"; then
        log_msg "Camera partition ${DUMP_PARTITION} exact size from SDM2 table: ${part_kb} KiB (x2 for decrypted + raw ciphertext)"
        need_kb=$((need_kb + part_kb * 2))
    else
        log_msg "WARN: Could not parse ${DUMP_PARTITION} size from partitions.txt; relying on r5_fastboot_cli statvfs DATA-length guard"
    fi
    if [ "$BACKUP_SCOPE" = "full" ]; then
        # Budget Cetus BootROM + 64 MiB OSPI-NOR + 8 MiB eMMC boot0/boot1 + 16 MiB ext4/log cushion + full raw nflasha
        need_kb=$((need_kb + 90176))
        if raw_kb="$(parse_partition_kb_from_table "${out_dir}/partitions.txt" "nflasha")"; then
            log_msg "Full backup budget includes complete eMMC user area (${raw_kb} KiB) + Cetus NOR (64 MiB) + eMMC boot0/boot1 (8 MiB) + 16 MiB ext4 cushion"
            need_kb=$((need_kb + raw_kb))
        else
            need_kb=$((need_kb + 1966080))
        fi
    fi
    if ! check_storage_free_kb "$out_dir" "$need_kb" "exact dump budget (${BACKUP_SCOPE})"; then
        LAST_DUMP_ERR="Insufficient free space for ${DUMP_PARTITION} (need ${need_kb} KiB)"
        if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
            log_msg "Rebooting camera cleanly before aborting due to low storage..."
            # shellcheck disable=SC2086
            "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || true
        fi
        return 4
    fi

    sha256_tmp="${out_dir}/SHA256SUMS.txt.tmp"
    sha512_tmp="${out_dir}/SHA512SUMS.txt.tmp"
    : > "$sha256_tmp" || return 4
    : > "$sha512_tmp" || return 4

    append_text_file_dual_hash "$out_dir" "darwin.txt" "$sha256_tmp" "$sha512_tmp" || return 5
    append_text_file_dual_hash "$out_dir" "partitions.txt" "$sha256_tmp" "$sha512_tmp" || return 5

    # Step 3b: Dump raw 4-sector SDM2 partition table (matches Python orchestrator completeness)
    log_msg "Step 3b/6: Dumping raw SDM2 partition table -> ${out_dir}/sdm2_partition_table.raw.bin"
    cli_rc=0
    # shellcheck disable=SC2086
    "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS "oem partition dump nflasha 0x0 0x4" "upload:${out_dir}/sdm2_partition_table.raw.bin" > "${out_dir}/dump_sdm2_table.log" 2>&1 || cli_rc=$?
    if [ "$cli_rc" -ne 0 ]; then
        capture_last_err_line "${out_dir}/dump_sdm2_table.log"
        if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
            "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || true
        fi
        [ "$cli_rc" -eq 7 ] && return 4
        return 5
    fi
    append_verified_dual_hash_from_log "${out_dir}/dump_sdm2_table.log" "sdm2_partition_table.raw.bin" "$sha256_tmp" "$sha512_tmp" || return 5

    # Step 4: Dump BootROM (atomic .part + wire-vs-disk SHA-256 & SHA-512 readback inside r5_fastboot_cli)
    if [ "$DUMP_BOOTROM" = "1" ]; then
        log_msg "Step 4/6: Dumping camera BootROM -> ${out_dir}/bootrom.bin"
        cli_rc=0
        # shellcheck disable=SC2086
        "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS "oem dumpbrom" "upload:${out_dir}/bootrom.bin" > "${out_dir}/dump_bootrom.log" 2>&1 || cli_rc=$?
        if [ "$cli_rc" -ne 0 ]; then
            capture_last_err_line "${out_dir}/dump_bootrom.log"
            if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
                "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || true
            fi
            [ "$cli_rc" -eq 7 ] && return 4
            return 5
        fi
        if [ ! -s "${out_dir}/bootrom.bin" ]; then
            LAST_DUMP_ERR="BootROM dump missing or empty"
            log_msg "ERROR: BootROM dump ${out_dir}/bootrom.bin is missing or empty!"
            return 5
        fi
        append_verified_dual_hash_from_log "${out_dir}/dump_bootrom.log" "bootrom.bin" "$sha256_tmp" "$sha512_tmp" || return 5
    else
        log_msg "Step 4/6: Skipping BootROM dump (DUMP_BOOTROM=${DUMP_BOOTROM})"
    fi

    # Step 4b: Save runtime-derived 64-byte eMMC AES-256-XTS key alongside backup files
    if [ "$DUMP_XTS_KEY" = "1" ]; then
        log_msg "Step 4b/6: Saving runtime-derived eMMC AES-256-XTS key -> ${out_dir}/emmc_xts_key.bin"
        cli_rc=0
        # shellcheck disable=SC2086
        "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS "oem dumpkey" "upload:${out_dir}/emmc_xts_key.bin" > "${out_dir}/dump_xts_key.log" 2>&1 || cli_rc=$?
        if [ "$cli_rc" -ne 0 ]; then
            capture_last_err_line "${out_dir}/dump_xts_key.log"
            if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
                "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || true
            fi
            [ "$cli_rc" -eq 7 ] && return 4
            return 5
        fi
        key_sz="$(wc -c < "${out_dir}/emmc_xts_key.bin" 2>/dev/null | tr -d ' ' || printf '0')"
        if [ "$key_sz" != "64" ]; then
            LAST_DUMP_ERR="Unexpected emmc_xts_key.bin size (${key_sz}, expected 64)"
            log_msg "ERROR: ${LAST_DUMP_ERR}"
            return 5
        fi
        append_verified_dual_hash_from_log "${out_dir}/dump_xts_key.log" "emmc_xts_key.bin" "$sha256_tmp" "$sha512_tmp" || return 5
        if command -v od >/dev/null 2>&1; then
            k1="$(od -An -tx1 -N32 "${out_dir}/emmc_xts_key.bin" 2>/dev/null | tr -d ' \t\r\n')"
            k2="$(od -An -tx1 -j32 -N32 "${out_dir}/emmc_xts_key.bin" 2>/dev/null | tr -d ' \t\r\n')"
            if [ "${#k1}" -eq 64 ] && [ "${#k2}" -eq 64 ]; then
                (umask 077 && printf '%s\n%s\n' "$k1" "$k2" > "${out_dir}/emmc_xts_key.hex") || return 5
                append_text_file_dual_hash "$out_dir" "emmc_xts_key.hex" "$sha256_tmp" "$sha512_tmp" || return 5
            fi
        fi
    fi

    # Step 5: Dump primary partition (atomic .part + wire-vs-disk SHA-256 & SHA-512 readback inside r5_fastboot_cli)
    log_msg "Step 5/6: Dumping partition ${DUMP_PARTITION} -> ${out_dir}/${DUMP_PARTITION}.bin"
    cli_rc=0
    # shellcheck disable=SC2086
    "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS "oem partition dump ${DUMP_PARTITION}" "upload:${out_dir}/${DUMP_PARTITION}.bin" > "${out_dir}/dump_${DUMP_PARTITION}.log" 2>&1 || cli_rc=$?
    if [ "$cli_rc" -ne 0 ]; then
        capture_last_err_line "${out_dir}/dump_${DUMP_PARTITION}.log"
        if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
            "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || true
        fi
        [ "$cli_rc" -eq 7 ] && return 4
        return 5
    fi

    if [ ! -s "${out_dir}/${DUMP_PARTITION}.bin" ]; then
        LAST_DUMP_ERR="Partition dump ${DUMP_PARTITION}.bin missing or empty"
        log_msg "ERROR: Partition dump ${out_dir}/${DUMP_PARTITION}.bin is missing or empty!"
        return 5
    fi
    append_verified_dual_hash_from_log "${out_dir}/dump_${DUMP_PARTITION}.log" "${DUMP_PARTITION}.bin" "$sha256_tmp" "$sha512_tmp" || return 5

    # Verify FAT boot sector signature (0x55AA at offset 510..511) for FAT partitions
    pgeom="$(parse_partition_geom_from_table "${out_dir}/partitions.txt" "$DUMP_PARTITION")"
    p_start_hex=""
    p_count_hex=""
    p_type=""
    if [ -n "$pgeom" ]; then
        # shellcheck disable=SC2086
        set -- $pgeom
        p_start_hex="${1:-}"
        p_count_hex="${2:-}"
        p_type="${3:-}"
    fi
    if [ "$p_type" = "fat" ] && command -v od >/dev/null 2>&1; then
        fat_sig="$(dd if="${out_dir}/${DUMP_PARTITION}.bin" bs=1 skip=510 count=2 2>/dev/null | od -An -tx1 | tr -d ' \t\r\n')"
        if [ "$fat_sig" != "55aa" ]; then
            LAST_DUMP_ERR="${DUMP_PARTITION}.bin FAT boot signature invalid (got '${fat_sig}', expected '55aa')"
            log_msg "ERROR: ${LAST_DUMP_ERR}"
            if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
                "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || true
            fi
            return 5
        fi
        log_msg "Verified FAT boot signature (0x55AA) in ${DUMP_PARTITION}.bin"
    fi

    # Step 5b: Also save raw ciphertext partition image so backup is offline-re-decryptable
    case "$p_start_hex" in
        ''|*[!0-9a-fA-F]*) p_start_hex="" ;;
    esac
    case "$p_count_hex" in
        ''|*[!0-9a-fA-F]*) p_count_hex="" ;;
    esac
    if [ -n "$p_start_hex" ] && [ -n "$p_count_hex" ]; then
        log_msg "Step 5b/6: Dumping raw ciphertext ${DUMP_PARTITION} (0x${p_start_hex} +0x${p_count_hex}) -> ${out_dir}/${DUMP_PARTITION}.raw.bin"
        cli_rc=0
        # shellcheck disable=SC2086
        "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS "oem partition dump nflasha 0x${p_start_hex} 0x${p_count_hex}" "upload:${out_dir}/${DUMP_PARTITION}.raw.bin" > "${out_dir}/dump_${DUMP_PARTITION}_raw.log" 2>&1 || cli_rc=$?
        if [ "$cli_rc" -ne 0 ]; then
            capture_last_err_line "${out_dir}/dump_${DUMP_PARTITION}_raw.log"
            if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
                "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || true
            fi
            [ "$cli_rc" -eq 7 ] && return 4
            return 5
        fi
        append_verified_dual_hash_from_log "${out_dir}/dump_${DUMP_PARTITION}_raw.log" "${DUMP_PARTITION}.raw.bin" "$sha256_tmp" "$sha512_tmp" || return 5
    fi

    # Step 5c/5d (BACKUP_SCOPE=full): Complete camera backup in one pass
    #   - Cetus status + JEDEC NOR ID, Cetus Mask BootROM (48 KiB), full Cetus OSPI-NOR (64 MiB)
    #   - eMMC hardware boot0 (nflashaB0) & boot1 (nflashaB1)
    #   - 100% of raw eMMC User Data Area (nflasha in <=512 MiB chunks)
    if [ "$BACKUP_SCOPE" = "full" ]; then
        log_msg "Step 5c/6 (full): Capturing Cetus info, Cetus BootROM (48 KiB), and full Cetus OSPI-NOR..."
        # shellcheck disable=SC2086
        if ! "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS "oem cetus" > "${out_dir}/cetus.txt" 2>&1; then
            capture_last_err_line "${out_dir}/cetus.txt"
            if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
                # shellcheck disable=SC2086
                "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || true
            fi
            return 5
        fi
        append_text_file_dual_hash "$out_dir" "cetus.txt" "$sha256_tmp" "$sha512_tmp" || return 5

        dump_rc=0
        dump_fastboot_artifact "$out_dir" "Cetus Mask BootROM (48 KiB)" "oem cetus dumpbrom" \
            "cetus_bootrom.bin" "dump_cetus_bootrom.log" "$sha256_tmp" "$sha512_tmp" 0 || dump_rc=$?
        [ "$dump_rc" -ne 0 ] && return "$dump_rc"

        dump_rc=0
        dump_fastboot_artifact "$out_dir" "Cetus OSPI-NOR Flash (full chip)" "oem cetus dumpnor" \
            "cetus_ospi_nor.bin" "dump_cetus_ospi_nor.log" "$sha256_tmp" "$sha512_tmp" 0 || dump_rc=$?
        [ "$dump_rc" -ne 0 ] && return "$dump_rc"

        log_msg "Step 5d/6 (full): Dumping eMMC hardware boot0 (nflashaB0) & boot1 (nflashaB1)..."
        dump_rc=0
        dump_fastboot_artifact "$out_dir" "eMMC boot0 (nflashaB0, exact EXT_CSD size)" "oem partition dump nflashaB0" \
            "emmc_boot0.bin" "dump_emmc_boot0.log" "$sha256_tmp" "$sha512_tmp" 0 || dump_rc=$?
        [ "$dump_rc" -ne 0 ] && return "$dump_rc"

        dump_rc=0
        dump_fastboot_artifact "$out_dir" "eMMC boot1 (nflashaB1, exact EXT_CSD size)" "oem partition dump nflashaB1" \
            "emmc_boot1.bin" "dump_emmc_boot1.log" "$sha256_tmp" "$sha512_tmp" 0 || dump_rc=$?
        [ "$dump_rc" -ne 0 ] && return "$dump_rc"

        raw_geom="$(parse_partition_geom_from_table "${out_dir}/partitions.txt" "nflasha")"
        raw_total_hex=""
        if [ -n "$raw_geom" ]; then
            # shellcheck disable=SC2086
            set -- $raw_geom
            raw_total_hex="${2:-}"
        fi
        case "$raw_total_hex" in
            ''|*[!0-9a-fA-F]*)
                LAST_DUMP_ERR="Failed to parse full nflasha sector count from partitions.txt"
                log_msg "ERROR: ${LAST_DUMP_ERR}"
                if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
                    # shellcheck disable=SC2086
                    "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || true
                fi
                return 5
                ;;
        esac

        raw_total_sec=$((0x${raw_total_hex}))
        raw_chunk_sec=$((0x100000)) # 512 MiB per chunk (fastboot_srv.c max raw count)
        log_msg "Step 5e/6 (full): Dumping complete eMMC User Area (0x${raw_total_hex} sectors = $((raw_total_sec / 2048)) MiB)..."
        raw_off_sec=0
        raw_part_idx=0
        while [ "$raw_off_sec" -lt "$raw_total_sec" ]; do
            raw_rem=$((raw_total_sec - raw_off_sec))
            if [ "$raw_rem" -gt "$raw_chunk_sec" ]; then
                raw_cnt="$raw_chunk_sec"
            else
                raw_cnt="$raw_rem"
            fi
            off_h="$(printf '%x' "$raw_off_sec")"
            cnt_h="$(printf '%x' "$raw_cnt")"
            raw_fn="emmc_user_part${raw_part_idx}_${off_h}_${cnt_h}.raw.bin"
            dump_rc=0
            dump_fastboot_artifact "$out_dir" \
                "eMMC user part ${raw_part_idx} (LBA 0x${off_h}, $((raw_cnt / 2048)) MiB)" \
                "oem partition dump nflasha ${off_h} ${cnt_h}" \
                "$raw_fn" "dump_emmc_user_part${raw_part_idx}.log" "$sha256_tmp" "$sha512_tmp" 0 || dump_rc=$?
            [ "$dump_rc" -ne 0 ] && return "$dump_rc"
            raw_off_sec=$((raw_off_sec + raw_cnt))
            raw_part_idx=$((raw_part_idx + 1))
        done
    fi

    if [ "$REBOOT_CAMERA_AFTER_BACKUP" = "1" ]; then
        if [ "$BACKUP_SCOPE" = "full" ] && [ "$CAPTURE_COLDBOOT_UART_SEC" -gt 0 ] && [ -c "$UART_DEV" ]; then
            log_msg "Rebooting camera and passively capturing ${CAPTURE_COLDBOOT_UART_SEC}s stock cold-boot UART log -> ${out_dir}/coldboot_uart.log"
            stty -F "$UART_DEV" 115200 raw -echo -parenb -cstopb cs8 2>/dev/null || true
            set_multi_en 1 || true
            cat "$UART_DEV" > "${out_dir}/coldboot_uart.log" 2>/dev/null &
            COLDBOOT_CAT_PID=$!
            # shellcheck disable=SC2086
            "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || log_msg "WARN: fastboot reboot returned non-zero"
            sleep "$CAPTURE_COLDBOOT_UART_SEC"
            kill "$COLDBOOT_CAT_PID" 2>/dev/null || true
            wait "$COLDBOOT_CAT_PID" 2>/dev/null || true
            COLDBOOT_CAT_PID=""
            set_multi_en 0 || true
            cb_sz="$(wc -c < "${out_dir}/coldboot_uart.log" 2>/dev/null | tr -d ' ' || printf '0')"
            log_msg "Captured coldboot_uart.log (${cb_sz} bytes)"
            append_text_file_dual_hash "$out_dir" "coldboot_uart.log" "$sha256_tmp" "$sha512_tmp" || true
        else
            log_msg "Rebooting camera cleanly via Fastboot..."
            # shellcheck disable=SC2086
            "$R5_FASTBOOT_CLI_BIN" $R5_FASTBOOT_CLI_EXTRA_ARGS reboot >/dev/null 2>&1 || log_msg "WARN: fastboot reboot returned non-zero"
        fi
    fi

    # Step 6: Commit verified dual-hash manifests atomically
    log_msg "Step 6/6: Finalizing dual-hash manifests -> ${out_dir}/SHA256SUMS.txt & SHA512SUMS.txt"
    mv "$sha256_tmp" "${out_dir}/SHA256SUMS.txt" || return 5
    mv "$sha512_tmp" "${out_dir}/SHA512SUMS.txt" || return 5

    sync 2>/dev/null || true
    log_msg "Read-only backup (scope=${BACKUP_SCOPE}) & dual-hash (SHA-256 + SHA-512) readback verification SUCCEEDED in ${out_dir}"
    return 0
}

probe_camera_into_fastboot() {
    # Stage A: Try once to bring a connected camera into Fastboot (18d1:4ee0).
    # Return codes:
    #   0 = 18d1:4ee0 enumerated on USB1
    #   1 = no camera detected yet (safe to stay in slow-blink standby)
    #   3 = payload error / SHA-256 mismatch (fatal -> 3-blink err-payload)
    #   5 = UART/HW fatal error OR camera booted fastboot on UART but USB failed (fatal -> 5-blink err-io)
    set -- inject \
        --uart "$UART_DEV" \
        --reset-gpio "$RESET_GPIO" \
        --multi-en-gpio "$MULTI_EN_GPIO" \
        --ready-timeout-ms 2500 \
        --payload "$PAYLOAD_PATH"
    if [ -n "$PAYLOAD_SHA256" ]; then
        set -- "$@" --expected-sha256 "$PAYLOAD_SHA256"
    fi
    if [ -n "$UNLOCK_CODE" ]; then
        set -- "$@" --unlock-code "$UNLOCK_CODE"
    fi

    if [ "$DRY_RUN" -eq 1 ]; then
        set_multi_en 1
        log_msg "[dry-run] probe: ${DUO_UART_BOOT_BIN} $* ${DUO_UART_BOOT_EXTRA_ARGS}"
        set_multi_en 0
        log_msg "[dry-run] probe: wait up to ${FASTBOOT_PROBE_SEC}s for ${FASTBOOT_USB_VID}:${FASTBOOT_USB_PID} (if absent, stay in slow-blink standby with MULTI_EN=0 and retry every ${CAMERA_RETRY_SEC}s)"
        return 0
    fi

    if check_fastboot_usb_present; then
        log_msg "Camera Fastboot USB device ${FASTBOOT_USB_VID}:${FASTBOOT_USB_PID} already present!"
        return 0
    fi

    probe_log="${RUN_DIR}/probe_uart.log"
    mkdir -p "$RUN_DIR" 2>/dev/null || true
    set_multi_en 1
    inj_rc=0
    # shellcheck disable=SC2086
    "$DUO_UART_BOOT_BIN" "$@" $DUO_UART_BOOT_EXTRA_ARGS > "$probe_log" 2>&1 || inj_rc=$?
    set_multi_en 0

    if [ "$inj_rc" -eq 3 ]; then
        capture_last_err_line "$probe_log"
        log_msg "ERROR: duo_uart_boot rejected payload (rc=3): ${LAST_DUMP_ERR}"
        return 3
    elif [ "$inj_rc" -eq 0 ]; then
        # Camera confirmed '[mira] fastboot ready' over UART -> wait briefly; if dwc2
        # port was powered down by a previous attempt-power-cycle, rebind dwc2 once.
        log_msg "Camera reported '[mira] fastboot ready' on Multi UART; waiting for USB ${FASTBOOT_USB_VID}:${FASTBOOT_USB_PID}..."
        if wait_for_fastboot_usb 4; then
            return 0
        fi
        log_msg "USB ${FASTBOOT_USB_VID}:${FASTBOOT_USB_PID} not yet visible; resetting Milk-V Duo dwc2 Host controller..."
        usb_bin="$(find_helper duo-usb-host.sh)"
        run_helper "$usb_bin" reset-host || true
        if wait_for_fastboot_usb "$FASTBOOT_WAIT_SEC"; then
            return 0
        fi
        LAST_DUMP_ERR="Camera booted fastboot on UART but USB 18d1:4ee0 did not enumerate (check USB1 cable to camera side Type-C, or Multi front-row USB 2.0 if built with USB_PORT=multi)"
        log_msg "ERROR: ${LAST_DUMP_ERR}"
        return 5
    elif [ "$inj_rc" -ne 1 ]; then
        capture_last_err_line "$probe_log"
        log_msg "ERROR: duo_uart_boot local/exec/signal failure (rc=${inj_rc}): ${LAST_DUMP_ERR}"
        return 5
    fi

    # inj_rc == 1 (banner not seen on UART): still check USB briefly in case Multi TX is disconnected
    if wait_for_fastboot_usb "$FASTBOOT_PROBE_SEC"; then
        return 0
    fi
    return 1
}

run_readonly_mode() {
    log_msg "=== Starting SAFE READ-ONLY BACKUP mode (no camera eMMC writes) ==="
    set_led slow

    # 1. Local pre-flight: payload exists & optional SHA-256 pin (3 blinks if missing/mismatch)
    if ! verify_payload_exists; then
        return 1
    fi

    if [ -z "$UNLOCK_CODE" ] && [ -z "${R5_UNLOCK_CODE:-}" ]; then
        log_msg "WARN: UNLOCK_CODE is empty! Sony A7R V (CXD90057) BootROM requires a valid 32-bit UNLOCK_CODE in /mnt/sd/r5-duo/r5-duo.conf (see https://github.com/DavidBuchanan314/ILCE-7M4-RE)."
    fi

    backend="$(select_backend)"
    log_msg "Selected execution backend: ${backend} (configured R5_BACKEND=${R5_BACKEND})"

    # 1b. Local pre-flight: required binaries and UART device exist (5 blinks if broken image)
    if [ "$DRY_RUN" -eq 0 ]; then
        if [ ! -x "$DUO_UART_BOOT_BIN" ] || [ ! -x "$R5_FASTBOOT_CLI_BIN" ] || [ ! -c "$UART_DEV" ]; then
            log_msg "ERROR: Missing runtime binary or UART device (uart_boot=${DUO_UART_BOOT_BIN}, fastboot=${R5_FASTBOOT_CLI_BIN}, uart=${UART_DEV})"
            write_last_status "err_io" "err-io" "Missing runtime binary or UART device"
            set_led err-io
            return 1
        fi
    fi

    # 1c. Local pre-flight: storage space check (4 blinks if full, after boot auto-expand)
    if [ "$DRY_RUN" -eq 0 ]; then
        if ! mkdir -p "$BACKUP_ROOT" 2>/dev/null; then
            log_msg "ERROR: Cannot create backup root ${BACKUP_ROOT}"
            write_last_status "err_space" "err-space" "Cannot create ${BACKUP_ROOT}"
            set_led err-space
            return 1
        fi
    fi
    preflight_kb="$MIN_FREE_KB"
    if [ "$BACKUP_SCOPE" = "full" ] && [ "$preflight_kb" -lt 2202009 ]; then
        preflight_kb=2202009
    fi
    if ! check_storage_free_kb "$BACKUP_ROOT" "$preflight_kb" "pre-flight floor (${BACKUP_SCOPE})"; then
        write_last_status "err_space" "err-space" "Free space below ${preflight_kb} KiB pre-flight floor (${BACKUP_SCOPE})"
        set_led err-space
        return 1
    fi

    # 2. Switch Milk-V Duo USB to Host mode (5 blinks if USB host broken)
    usb_bin="$(find_helper duo-usb-host.sh)"
    if ! run_helper "$usb_bin" host; then
        log_msg "ERROR: Failed to switch Milk-V Duo to USB Host mode."
        write_last_status "err_io" "err-io" "Failed to switch USB to Host mode"
        set_led err-io
        return 1
    fi

    # 3. Camera discovery / standby loop (unified for BOTH pure-C and Python backends!):
    #    Supports BOTH plug-camera-first AND power-Duo-first-then-plug-camera!
    #    No camera connected yet is STANDBY (slow 1 Hz blink, GP8=0 isolated), NOT an error.
    attempt=0
    while :; do
        attempt=$((attempt + 1))
        probe_rc=0
        probe_camera_into_fastboot || probe_rc=$?
        if [ "$probe_rc" -eq 0 ]; then
            break
        elif [ "$probe_rc" -eq 3 ]; then
            write_last_status "err_payload" "err-payload" "${LAST_DUMP_ERR:-Payload error}"
            set_led err-payload
            return 1
        elif [ "$probe_rc" -ne 1 ]; then
            write_last_status "err_io" "err-io" "${LAST_DUMP_ERR:-Probe hardware/USB error}"
            set_led err-io
            return 1
        fi

        if [ "$attempt" -eq 1 ]; then
            if [ -z "$UNLOCK_CODE" ] && [ -z "${R5_UNLOCK_CODE:-}" ]; then
                log_msg "No camera detected yet; entering standby (LED slow 1 Hz, GP8=0 isolated). NOTE: UNLOCK_CODE is empty in r5-duo.conf."
                write_last_status "standby" "slow" "Waiting for camera (WARN: UNLOCK_CODE not set in r5-duo.conf)"
            else
                log_msg "No camera detected yet; entering standby (LED slow 1 Hz, GP8=0 isolated). Plug Multi UART + camera USB Type-C (or Multi front-row USB 2.0 if built with USB_PORT=multi) to USB1."
                write_last_status "standby" "slow" "Waiting for camera (Multi UART + USB1 to camera Type-C)"
            fi
        fi
        if [ "$ONCE_MODE" -eq 1 ]; then
            log_msg "One-shot mode: no camera detected; staying isolated (GP8=0)."
            return 1
        fi
        sleep "$CAMERA_RETRY_SEC"
    done

    # 4. Camera enumerated -> allocate collision-free backup dir & run active backup (LED fast 5 Hz)
    if ! out_dir="$(allocate_unique_backup_dir "$BACKUP_ROOT")"; then
        log_msg "ERROR: Failed to allocate unique backup directory under ${BACKUP_ROOT}"
        write_last_status "err_space" "err-space" "Failed to allocate backup directory"
        set_led err-space
        return 1
    fi

    set_led fast
    dump_rc=0
    if [ "$backend" = "python" ]; then
        run_readonly_python "$out_dir" 1 || dump_rc=$?
    else
        run_readonly_pure_c_dump "$out_dir" || dump_rc=$?
    fi

    if [ "$dump_rc" -eq 4 ]; then
        log_msg "ERROR: Insufficient storage space for camera backup (LED=err-space, 4 blinks)"
        write_last_status "err_space" "err-space" "${LAST_DUMP_ERR:-Insufficient space for ${DUMP_PARTITION}}" "$out_dir"
        set_led err-space
        return 1
    elif [ "$dump_rc" -ne 0 ]; then
        log_msg "ERROR: Camera dump or dual-hash readback verification failed (rc=${dump_rc}, LED=err-io, 5 blinks)"
        write_last_status "err_io" "err-io" "${LAST_DUMP_ERR:-Camera transfer or dual-hash readback failed (rc=${dump_rc})}" "$out_dir"
        set_led err-io
        return 1
    fi

    # 5. Solid ON LED -> verified complete, GP8=0 isolated, stop (never loop-reset camera!)
    set_multi_en 0
    set_led on
    write_last_status "ok" "on" "Backup & dual-hash (SHA-256+SHA-512) readback verified" "$out_dir"
    log_msg "=== Backup complete! LED is SOLID ON — safe to power off or unplug ==="
    return 0
}

run_opengate_mode() {
    log_msg "=== Starting SAFE PURE-RAM OPEN GATE AUTO-INJECTION mode (one-shot, zero flash writes) ==="

    opengate_marker="${RUN_DIR}/opengate.done"
    if [ "$DRY_RUN" -eq 0 ] && [ "$ONCE_MODE" -eq 0 ] && [ -f "$opengate_marker" ]; then
        log_msg "One-shot guard: ${opengate_marker} already present for this Duo boot; skipping unattended re-injection."
        return 0
    fi

    if [ -z "$UNLOCK_CODE" ] && [ -n "${R5_UNLOCK_CODE:-}" ]; then
        UNLOCK_CODE="$R5_UNLOCK_CODE"
    fi
    if ! validate_unlock_code "err_config" 1; then
        return 1
    fi

    case "$OPENGATE_WAIT_BUTTON" in
        0|1) ;;
        *)
            log_msg "ERROR: Invalid OPENGATE_WAIT_BUTTON='${OPENGATE_WAIT_BUTTON}' (expected 0 or 1)"
            write_last_status "err_config" "err-payload" "Invalid OPENGATE_WAIT_BUTTON"
            set_led err-payload
            return 1
            ;;
    esac
    for _tpair in \
        "OPENGATE_TRANSMIT_START_MS:${OPENGATE_TRANSMIT_START_MS}" \
        "OPENGATE_RECORD_GAP_MS:${OPENGATE_RECORD_GAP_MS}" \
        "OPENGATE_READY_TIMEOUT_MS:${OPENGATE_READY_TIMEOUT_MS}"; do
        _tk="${_tpair%%:*}"
        _tv="${_tpair#*:}"
        case "$_tv" in
            ''|*[!0-9]*)
                log_msg "ERROR: Invalid ${_tk}='${_tv}' (expected non-negative integer ms)"
                write_last_status "err_config" "err-payload" "Invalid ${_tk}"
                set_led err-payload
                return 1
                ;;
        esac
    done

    if [ -n "$OPENGATE_PAYLOAD_SHA256" ]; then
        OPENGATE_PAYLOAD_SHA256="$(printf '%s' "$OPENGATE_PAYLOAD_SHA256" | tr 'A-F' 'a-f')"
        case "$OPENGATE_PAYLOAD_SHA256" in
            *[!0-9a-f]*)
                log_msg "ERROR: Invalid OPENGATE_PAYLOAD_SHA256='${OPENGATE_PAYLOAD_SHA256}' (must be 64 hex chars)"
                write_last_status "err_payload" "err-payload" "Invalid OPENGATE_PAYLOAD_SHA256 format"
                set_led err-payload
                return 1
                ;;
        esac
        if [ "${#OPENGATE_PAYLOAD_SHA256}" -ne 64 ]; then
            log_msg "ERROR: Invalid OPENGATE_PAYLOAD_SHA256 length (${#OPENGATE_PAYLOAD_SHA256}, expected 64 hex chars)"
            write_last_status "err_payload" "err-payload" "Invalid OPENGATE_PAYLOAD_SHA256 length"
            set_led err-payload
            return 1
        fi
    fi

    # Automatically fall back to FAT32 /boot/r5-duo/opengate_mvp1.bin if primary path is absent
    if [ ! -s "$OPENGATE_PAYLOAD_PATH" ] && [ -s "${BOOT_DATA_DIR}/opengate_mvp1.bin" ]; then
        OPENGATE_PAYLOAD_PATH="${BOOT_DATA_DIR}/opengate_mvp1.bin"
        log_msg "Using Open Gate payload from FAT32 boot partition: ${OPENGATE_PAYLOAD_PATH}"
    fi

    if [ -f "$OPENGATE_PAYLOAD_PATH" ] && [ ! -s "$OPENGATE_PAYLOAD_PATH" ]; then
        log_msg "ERROR: Open Gate payload is empty (0 bytes): ${OPENGATE_PAYLOAD_PATH}"
        write_last_status "err_payload" "err-payload" "Empty opengate_mvp1.bin"
        set_led err-payload
        return 1
    fi

    if [ -s "$OPENGATE_PAYLOAD_PATH" ]; then
        psize="$(wc -c < "$OPENGATE_PAYLOAD_PATH" 2>/dev/null | tr -d ' ')"
        log_msg "Found Open Gate payload: ${OPENGATE_PAYLOAD_PATH} (${psize} bytes)"
        if [ -n "$OPENGATE_PAYLOAD_SHA256" ]; then
            actual_sha=""
            if command -v sha256sum >/dev/null 2>&1; then
                actual_sha="$(sha256sum "$OPENGATE_PAYLOAD_PATH" | awk '{print $1}' | tr 'A-F' 'a-f')"
            elif command -v shasum >/dev/null 2>&1; then
                actual_sha="$(shasum -a 256 "$OPENGATE_PAYLOAD_PATH" | awk '{print $1}' | tr 'A-F' 'a-f')"
            elif command -v openssl >/dev/null 2>&1; then
                actual_sha="$(openssl dgst -sha256 "$OPENGATE_PAYLOAD_PATH" | awk '{print $NF}' | tr 'A-F' 'a-f')"
            fi
            if [ -z "$actual_sha" ] || [ "$actual_sha" != "$OPENGATE_PAYLOAD_SHA256" ]; then
                log_msg "ERROR: opengate_mvp1.bin SHA-256 mismatch (expected=${OPENGATE_PAYLOAD_SHA256}, actual=${actual_sha})"
                write_last_status "err_payload" "err-payload" "opengate_mvp1.bin SHA-256 mismatch"
                set_led err-payload
                return 1
            fi
            log_msg "Verified Open Gate payload SHA-256: ${actual_sha}"
        fi
    elif [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] payload '${OPENGATE_PAYLOAD_PATH}' (and '${BOOT_DATA_DIR}/opengate_mvp1.bin') not present on host (on Milk-V Duo, missing payload sets LED 'err-payload' 3-blink and aborts)"
    else
        log_msg "ERROR: Missing Open Gate payload: ${OPENGATE_PAYLOAD_PATH} (also checked ${BOOT_DATA_DIR}/opengate_mvp1.bin)"
        write_last_status "err_payload" "err-payload" "Missing opengate_mvp1.bin"
        set_led err-payload
        return 1
    fi

    og_log_out="$OPENGATE_LOG_OUT"
    if [ -z "$og_log_out" ]; then
        if [ "$DRY_RUN" -eq 1 ]; then
            og_log_out="${LOG_DIR}/opengate-last.log"
        elif mkdir -p "$LOG_DIR" 2>/dev/null && [ -w "$LOG_DIR" ]; then
            og_log_out="${LOG_DIR}/opengate-last.log"
        elif mkdir -p "$FALLBACK_LOG_DIR" 2>/dev/null && [ -w "$FALLBACK_LOG_DIR" ]; then
            og_log_out="${FALLBACK_LOG_DIR}/opengate-last.log"
        else
            og_log_out="/tmp/r5-duo-opengate-last.log"
        fi
    elif [ "$DRY_RUN" -eq 0 ]; then
        mkdir -p "$(dirname "$og_log_out")" 2>/dev/null || true
    fi

    set -- inject \
        --no-wait-ready \
        --uart "$UART_DEV" \
        --reset-gpio "$RESET_GPIO" \
        --multi-en-gpio "$MULTI_EN_GPIO" \
        --transmit-start-ms "$OPENGATE_TRANSMIT_START_MS" \
        --record-gap-ms "$OPENGATE_RECORD_GAP_MS" \
        --ready-timeout-ms "$OPENGATE_READY_TIMEOUT_MS" \
        --log-out "$og_log_out" \
        --payload "$OPENGATE_PAYLOAD_PATH" \
        --unlock-code "$UNLOCK_CODE"
    if [ -n "$OPENGATE_PAYLOAD_SHA256" ]; then
        set -- "$@" --expected-sha256 "$OPENGATE_PAYLOAD_SHA256"
    fi
    if [ "$OPENGATE_WAIT_BUTTON" = "1" ]; then
        set -- "$@" --wait-button --button-gpio "$MODE_BUTTON_GPIO"
    fi

    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] one-shot guard marker: ${opengate_marker}"
        if [ "$OPENGATE_WAIT_BUTTON" != "1" ]; then
            set_multi_en 1
        else
            log_msg "[dry-run] OPENGATE_WAIT_BUTTON=1: keeping MULTI_EN=0 (Hi-Z isolated) until duo_uart_boot --wait-button triggers"
        fi
        log_msg "[dry-run] opengate: ${DUO_UART_BOOT_BIN} $* ${DUO_UART_BOOT_EXTRA_ARGS}"
        set_multi_en 0
        log_msg "[dry-run] opengate: on rc=0 would write status 'opengate_ok' and set LED 'on'"
        return 0
    fi

    if [ ! -x "$DUO_UART_BOOT_BIN" ] || [ ! -c "$UART_DEV" ]; then
        log_msg "ERROR: Missing duo_uart_boot or UART device (uart_boot=${DUO_UART_BOOT_BIN}, uart=${UART_DEV})"
        write_last_status "err_io" "err-io" "Missing duo_uart_boot or UART device"
        set_led err-io
        return 1
    fi

    mkdir -p "$RUN_DIR" 2>/dev/null || true
    printf '%s\n' "$(timestamp_utc)" > "$opengate_marker" 2>/dev/null || true

    if [ "$OPENGATE_WAIT_BUTTON" = "1" ]; then
        set_led slow
        log_msg "Waiting for GP7 trigger button (GPIO ${MODE_BUTTON_GPIO}) with MULTI_EN=0 (Hi-Z isolated) before one-shot Open Gate injection..."
    else
        set_led fast
        set_multi_en 1
    fi

    inj_rc=0
    # shellcheck disable=SC2086
    "$DUO_UART_BOOT_BIN" "$@" $DUO_UART_BOOT_EXTRA_ARGS || inj_rc=$?
    set_multi_en 0

    if [ -r "$og_log_out" ] && [ -n "$LOG_FILE" ]; then
        cat "$og_log_out" >> "$LOG_FILE" 2>/dev/null || true
    fi

    if [ "$inj_rc" -eq 0 ]; then
        set_led on
        write_last_status "opengate_ok" "on" "Open Gate RAM payload injected (${OPENGATE_PAYLOAD_PATH})"
        log_msg "=== Open Gate one-shot injection SUCCEEDED (rc=0, LED=on, GP8=0 isolated) ==="
        return 0
    elif [ "$inj_rc" -eq 3 ]; then
        write_last_status "err_payload" "err-payload" "Open Gate payload rejected by duo_uart_boot (rc=3)"
        set_led err-payload
        return 1
    else
        write_last_status "err_io" "err-io" "Open Gate UART injection failed (rc=${inj_rc})"
        set_led err-io
        return 1
    fi
}

run_bridge_mode() {
    log_msg "=== Starting UART BRIDGE mode (uart_boot 1) ==="
    usb_bin="$(find_helper duo-usb-host.sh)"
    if [ "$BRIDGE_ENABLE_USB_HOST" = "1" ]; then
        log_msg "BRIDGE_ENABLE_USB_HOST=1: switching USB to Host mode as requested"
        run_helper "$usb_bin" host || {
            log_msg "ERROR: Failed to enable USB Host in bridge mode"
            set_led err-io
            return 1
        }
    else
        log_msg "Debug/Bridge mode: ensuring USB Device (RNDIS SSH) mode is active..."
        run_helper "$usb_bin" device || log_msg "WARN: duo-usb-host.sh device returned non-zero; continuing bridge startup"
    fi

    set_led double

    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would start UART bridge (MULTI_EN managed on-demand, starts 0 isolated): ${DUO_UART_BOOT_BIN} bridge --listen-tcp ${BRIDGE_LISTEN_TCP} --uart ${UART_DEV} --reset-gpio ${RESET_GPIO} --multi-en-gpio ${MULTI_EN_GPIO} ${DUO_UART_BOOT_EXTRA_ARGS}"
        return 0
    fi

    if [ ! -x "$DUO_UART_BOOT_BIN" ]; then
        log_msg "ERROR: duo_uart_boot binary not found or not executable: ${DUO_UART_BOOT_BIN}"
        set_led err-io
        return 1
    fi

    # If BRIDGE_LISTEN_TCP binds a specific IP (e.g. 192.168.42.1:4800), wait briefly
    # for usb0 to finish acquiring it so bind() does not fail with EADDRNOTAVAIL.
    listen_ip="${BRIDGE_LISTEN_TCP%:*}"
    if [ -n "$listen_ip" ] && [ "$listen_ip" != "0.0.0.0" ] && [ "$listen_ip" != "127.0.0.1" ]; then
        wait_ip=0
        while [ "$wait_ip" -lt 5 ]; do
            if ip -4 addr show 2>/dev/null | grep -q "inet ${listen_ip}/" || \
               ifconfig 2>/dev/null | grep -q "inet addr:${listen_ip} "; then
                break
            fi
            sleep 1
            wait_ip=$((wait_ip + 1))
        done
    fi

    # Keep MULTI_EN=0 while idle; duo_uart_boot asserts MULTI_EN=1 only during active client commands
    set_multi_en 0
    log_msg "Launching ${DUO_UART_BOOT_BIN} bridge on ${BRIDGE_LISTEN_TCP} (UART ${UART_DEV}, RESET GPIO ${RESET_GPIO}, MULTI_EN GPIO ${MULTI_EN_GPIO} on-demand)..."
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

    log_msg "Idle and waiting in manual mode."
    if [ "$MANUAL_BUTTON_TRIGGER" = "1" ]; then
        log_msg "GP7 button trigger enabled: press GP7 (Pin 10) LOW to start a single readonly backup pass."
    fi

    while :; do
        if [ "$MANUAL_BUTTON_TRIGGER" = "1" ] && is_button_pressed; then
            log_msg "GP7 button press detected in manual mode -> starting one-shot readonly backup"
            saved_once="$ONCE_MODE"
            ONCE_MODE=1
            if run_readonly_mode; then
                log_msg "Button-triggered backup succeeded; keeping LED solid ON until next button press or reboot"
            else
                log_msg "Button-triggered backup did not complete; returning to manual idle once button releases"
            fi
            ONCE_MODE="$saved_once"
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
                printf '[r5-duo-runner] ERROR: --mode requires readonly|opengate|bridge|manual\n' >&2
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

# Step 1: Always configure pinmux first (guarantees GP8 OE LOW, GP6 RESET Hi-Z & GP12/GP13 untouched)
pinmux_bin="$(find_helper duo-pinmux-setup.sh)"
if ! run_helper "$pinmux_bin"; then
    log_msg "ERROR: Pinmux setup failed!"
    set_led err-io
    exit 1
fi

# Step 1b: Self-healing first-boot rootfs expansion (zero SSH needed on fresh SD cards)
if [ "$AUTO_EXPAND_ROOTFS" = "1" ]; then
    expand_bin="$(find_helper duo-expand-rootfs.sh)"
    if [ -x "$expand_bin" ]; then
        if [ "$DRY_RUN" -eq 1 ]; then
            "$expand_bin" --dry-run --auto || true
        else
            "$expand_bin" --auto || log_msg "WARN: auto rootfs expansion skipped or returned non-zero"
        fi
    fi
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
    opengate)
        run_opengate_mode
        ;;
    bridge)
        run_bridge_mode
        ;;
    manual)
        run_manual_mode
        ;;
esac
