#!/bin/sh
# SPDX-License-Identifier: MIT
# ==============================================================================
# Milk-V Duo Onboard Blue LED Controller (XGPIOC24 / sysfs GPIO 440)
# ==============================================================================
# Controls the Milk-V Duo onboard status LED with PID-safe background patterns
# and cleanly neutralizes the default Milk-V Duo /mnt/system/blink.sh conflict.
#
# Usage:
#   duo-led.sh [--dry-run] [--config FILE] <pattern>
#
# Patterns:
#   off         : LED permanently OFF
#   on          : LED solid ON (backup & dual-hash verification succeeded)
#   slow        : Slow blink ~1 Hz (standby / waiting for camera)
#   fast        : Fast blink ~5 Hz (camera detected, backup & verify active)
#   double      : Double blink + pause (debug / bridge mode active)
#   err-payload : 3 blinks + 1.5s pause (missing or invalid fastboot.bin; alias: error)
#   err-space   : 4 blinks + 1.5s pause (SD card full even after auto-expand)
#   err-io      : 5 blinks + 1.5s pause (USB / transfer / dual-hash readback failure)
#   status      : Print current LED daemon / GPIO state
# ==============================================================================

set -eu

DRY_RUN=0
CONFIG_OVERRIDE=""
PATTERN=""

# Defaults (may be overridden by /etc/r5-duo.conf, /mnt/sd/r5-duo/r5-duo.conf, /boot/r5-duo/r5-duo.conf)
LED_GPIO="auto"
LED_ACTIVE_LOW="0"
RUN_DIR="/var/run/r5-duo"
LED_PID_FILE="/var/run/r5-duo/led.pid"
SD_DATA_DIR="/mnt/sd/r5-duo"
BOOT_DATA_DIR="/boot/r5-duo"

usage() {
    cat <<'EOF'
Usage: duo-led.sh [--dry-run] [--config FILE] <off|on|slow|fast|double|err-payload|err-space|err-io|error|status>

Status patterns:
  off          LED off (stops background blinker)
  on           Solid ON (backup & dual-hash verification SUCCEEDED; safe to unplug)
  slow         Slow blink 1 Hz (standby / waiting for camera)
  fast         Fast blink 5 Hz (camera active: dumping & verifying)
  double       2 blinks + pause (debug / bridge mode)
  err-payload  3 blinks + 1.5s pause (missing fastboot.bin; alias: error)
  err-space    4 blinks + 1.5s pause (SD card full)
  err-io       5 blinks + 1.5s pause (camera transfer / dual-hash readback failure)
  status       Show LED GPIO and blinker process status
EOF
}

log_msg() {
    printf '[duo-led] %s\n' "$1"
}

source_conf_file() {
    _scf_path="$1"
    [ -r "$_scf_path" ] || return 0
    _scf_tmp="/tmp/.r5-duo-led-conf.$$"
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
            log_msg "ERROR: config file not readable: ${CONFIG_OVERRIDE}"
            exit 2
        fi
        source_conf_file "$CONFIG_OVERRIDE"
    else
        source_conf_file /etc/r5-duo.conf
        source_conf_file "${SD_DATA_DIR}/r5-duo.conf"
        source_conf_file "${BOOT_DATA_DIR}/r5-duo.conf"
    fi
}

resolve_led_gpio() {
    if [ "$LED_GPIO" = "auto" ] || [ -z "$LED_GPIO" ]; then
        detected=""
        for bf in /mnt/system/blink.sh /mnt/system/blink.sh.disabled; do
            if [ -r "$bf" ]; then
                detected="$(sed -n 's/^[[:space:]]*LED_\(PIN\|GPIO\)=\([0-9][0-9]*\).*/\2/p' "$bf" 2>/dev/null | head -n 1 || true)"
                [ -n "$detected" ] && break
            fi
        done
        if [ -z "$detected" ] && [ -r /proc/device-tree/model ]; then
            if tr -d '\0' < /proc/device-tree/model 2>/dev/null | grep -qi '256m'; then
                detected="354"
            fi
        fi
        if [ -z "$detected" ] && [ -r /proc/meminfo ]; then
            mem_kb="$(awk '/^MemTotal:/ {print $2; exit}' /proc/meminfo 2>/dev/null || printf '0')"
            case "$mem_kb" in
                ''|*[!0-9]*) mem_kb=0 ;;
            esac
            if [ "$mem_kb" -gt 65536 ]; then
                detected="354"
            fi
        fi
        LED_GPIO="${detected:-440}"
    fi

    case "$LED_GPIO" in
        ''|*[!0-9]*)
            log_msg "ERROR: Invalid LED_GPIO='${LED_GPIO}'"
            exit 1
            ;;
        496|497|508|509)
            log_msg "ERROR: Refusing to use LED_GPIO=${LED_GPIO} (reserved for Debug UART0 console!)"
            exit 1
            ;;
    esac
}

# Stop Milk-V Duo's built-in /mnt/system/blink.sh if it is running and fighting
# over GPIO 440 (XGPIOC24).
stop_default_blink_sh() {
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would check and stop any conflicting /mnt/system/blink.sh process"
        return 0
    fi

    # Match standalone blink.sh processes only; never kill `sh -c` wrappers, self, or parent.
    pids="$(ps 2>/dev/null | awk '$0 !~ /sh -c/ && $0 ~ /(^|[ \/])blink\.sh([ ]|$)/ {print $1}' || true)"
    if [ -n "$pids" ]; then
        for pid in $pids; do
            if [ "$pid" != "$$" ] && [ "$pid" != "${PPID:-0}" ]; then
                kill "$pid" 2>/dev/null || true
            fi
        done
    fi
}

stop_existing_blinker() {
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would stop existing blinker using PID file ${LED_PID_FILE}"
        return 0
    fi

    if [ -f "$LED_PID_FILE" ]; then
        old_pid="$(cat "$LED_PID_FILE" 2>/dev/null || true)"
        pid_ok=0
        case "$old_pid" in
            ''|*[!0-9]*) pid_ok=0 ;;
            *)
                if kill -0 "$old_pid" 2>/dev/null; then
                    if [ ! -r "/proc/${old_pid}/cmdline" ] || \
                       tr '\0' ' ' < "/proc/${old_pid}/cmdline" 2>/dev/null | grep -q 'duo-led'; then
                        pid_ok=1
                    fi
                fi
                ;;
        esac
        if [ "$pid_ok" -eq 1 ]; then
            kill "$old_pid" 2>/dev/null || true
            # Give worker a brief moment to exit cleanly
            sleep 0.1 2>/dev/null || sleep 1
            if kill -0 "$old_pid" 2>/dev/null; then
                kill -9 "$old_pid" 2>/dev/null || true
            fi
        fi
        rm -f "$LED_PID_FILE"
    fi
}

gpio_dir() {
    printf '/sys/class/gpio/gpio%s' "$LED_GPIO"
}

gpio_init() {
    gdir="$(gpio_dir)"
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would export GPIO ${LED_GPIO} (${gdir}) and set direction=out"
        return 0
    fi

    if [ ! -d "$gdir" ]; then
        if [ -w /sys/class/gpio/export ]; then
            printf '%s' "$LED_GPIO" > /sys/class/gpio/export 2>/dev/null || true
        else
            log_msg "WARN: /sys/class/gpio/export not writable; cannot control GPIO ${LED_GPIO}"
            return 1
        fi
    fi

    if [ -w "${gdir}/direction" ]; then
        printf 'out' > "${gdir}/direction" 2>/dev/null || true
    fi
    return 0
}

led_raw_set() {
    want="$1" # 1 = ON, 0 = OFF
    if [ "$LED_ACTIVE_LOW" = "1" ]; then
        if [ "$want" = "1" ]; then
            phys="0"
        else
            phys="1"
        fi
    else
        phys="$want"
    fi

    if [ "$DRY_RUN" -eq 1 ]; then
        return 0
    fi

    vfile="$(gpio_dir)/value"
    if [ -w "$vfile" ]; then
        printf '%s' "$phys" > "$vfile" 2>/dev/null || true
    fi
}

# Portable short sleep: BusyBox sleep supports fractional seconds, but fall back
# to integer sleep if a minimal sleep binary rejects decimals.
msleep() {
    secs="$1"
    sleep "$secs" 2>/dev/null || sleep 1
}

blink_worker() {
    mode="$1"
    trap 'led_raw_set 0; exit 0' INT TERM HUP

    while :; do
        case "$mode" in
            slow)
                # 1 Hz: 0.5s ON, 0.5s OFF
                led_raw_set 1
                msleep 0.5
                led_raw_set 0
                msleep 0.5
                ;;
            fast)
                # 5 Hz: 0.1s ON, 0.1s OFF
                led_raw_set 1
                msleep 0.1
                led_raw_set 0
                msleep 0.1
                ;;
            double)
                # 2 blinks + 1.2s pause (debug / bridge mode)
                led_raw_set 1; msleep 0.12; led_raw_set 0; msleep 0.12
                led_raw_set 1; msleep 0.12; led_raw_set 0; msleep 1.20
                ;;
            err-payload|error)
                # 3 blinks + 1.5s pause (missing/invalid fastboot.bin)
                led_raw_set 1; msleep 0.12; led_raw_set 0; msleep 0.12
                led_raw_set 1; msleep 0.12; led_raw_set 0; msleep 0.12
                led_raw_set 1; msleep 0.12; led_raw_set 0; msleep 1.50
                ;;
            err-space)
                # 4 blinks + 1.5s pause (SD card full)
                led_raw_set 1; msleep 0.12; led_raw_set 0; msleep 0.12
                led_raw_set 1; msleep 0.12; led_raw_set 0; msleep 0.12
                led_raw_set 1; msleep 0.12; led_raw_set 0; msleep 0.12
                led_raw_set 1; msleep 0.12; led_raw_set 0; msleep 1.50
                ;;
            err-io)
                # 5 blinks + 1.5s pause (transfer / dual-hash readback failure)
                led_raw_set 1; msleep 0.12; led_raw_set 0; msleep 0.12
                led_raw_set 1; msleep 0.12; led_raw_set 0; msleep 0.12
                led_raw_set 1; msleep 0.12; led_raw_set 0; msleep 0.12
                led_raw_set 1; msleep 0.12; led_raw_set 0; msleep 0.12
                led_raw_set 1; msleep 0.12; led_raw_set 0; msleep 1.50
                ;;
            *)
                exit 1
                ;;
        esac
    done
}

start_blinker() {
    mode="$1"
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would start background LED blinker pattern='${mode}' on GPIO ${LED_GPIO} (PID file: ${LED_PID_FILE})"
        return 0
    fi

    mkdir -p "$RUN_DIR" 2>/dev/null || true
    # Detach stdio so callers / init scripts never hang waiting on pipes
    blink_worker "$mode" </dev/null >/dev/null 2>&1 &
    worker_pid="$!"
    printf '%s\n' "$worker_pid" > "$LED_PID_FILE"
    printf '%s\n' "$mode" > "${RUN_DIR}/led.pattern" 2>/dev/null || true
    log_msg "pattern=${mode} gpio=${LED_GPIO} pid=${worker_pid}"
}

show_status() {
    gdir="$(gpio_dir)"
    pat="unknown"
    if [ -f "${RUN_DIR}/led.pattern" ]; then
        pat="$(cat "${RUN_DIR}/led.pattern" 2>/dev/null || printf 'unknown')"
    fi
    pid_info="none"
    if [ -f "$LED_PID_FILE" ]; then
        p="$(cat "$LED_PID_FILE" 2>/dev/null || true)"
        if [ -n "$p" ] && kill -0 "$p" 2>/dev/null; then
            pid_info="running (pid ${p})"
        else
            pid_info="stale (${p})"
        fi
    fi
    val="unexported"
    if [ -r "${gdir}/value" ]; then
        val="$(cat "${gdir}/value" 2>/dev/null || printf 'unreadable')"
    fi
    log_msg "gpio=${LED_GPIO} active_low=${LED_ACTIVE_LOW} pattern=${pat} blinker=${pid_info} sysfs_value=${val}"
}

# Parse CLI arguments
while [ "$#" -gt 0 ]; do
    case "$1" in
        --dry-run)
            DRY_RUN=1
            shift
            ;;
        --config)
            if [ "$#" -lt 2 ]; then
                log_msg "ERROR: --config requires a file path"
                exit 2
            fi
            CONFIG_OVERRIDE="$2"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        off|on|slow|fast|double|err-payload|err-space|err-io|error|status)
            PATTERN="$1"
            shift
            ;;
        *)
            log_msg "ERROR: unknown argument: $1"
            usage
            exit 2
            ;;
    esac
done

if [ -z "$PATTERN" ]; then
    usage
    exit 2
fi

load_config
resolve_led_gpio

case "$PATTERN" in
    status)
        show_status
        exit 0
        ;;
    off)
        stop_default_blink_sh
        stop_existing_blinker
        gpio_init || true
        led_raw_set 0
        if [ "$DRY_RUN" -eq 1 ]; then
            log_msg "[dry-run] would set GPIO ${LED_GPIO} OFF"
        else
            mkdir -p "$RUN_DIR" 2>/dev/null || true
            printf 'off\n' > "${RUN_DIR}/led.pattern" 2>/dev/null || true
            log_msg "pattern=off gpio=${LED_GPIO}"
        fi
        ;;
    on)
        stop_default_blink_sh
        stop_existing_blinker
        gpio_init || true
        led_raw_set 1
        if [ "$DRY_RUN" -eq 1 ]; then
            log_msg "[dry-run] would set GPIO ${LED_GPIO} solid ON"
        else
            mkdir -p "$RUN_DIR" 2>/dev/null || true
            printf 'on\n' > "${RUN_DIR}/led.pattern" 2>/dev/null || true
            log_msg "pattern=on gpio=${LED_GPIO}"
        fi
        ;;
    slow|fast|double|err-payload|err-space|err-io|error)
        stop_default_blink_sh
        stop_existing_blinker
        gpio_init || true
        start_blinker "$PATTERN"
        ;;
esac
