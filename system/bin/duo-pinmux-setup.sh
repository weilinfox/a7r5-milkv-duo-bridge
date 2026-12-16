#!/bin/sh
# SPDX-License-Identifier: MIT
# ==============================================================================
# Milk-V Duo Pinmux & Safe GPIO Setup for Sony A7R V Bridge
# ==============================================================================
# Configures Milk-V Duo (CV1800B / Duo 256M) 40-pin header:
#   - GP4 (Pin 6)      : Camera UART TX (default UART2_TX -> /dev/ttyS2)
#   - GP5 (Pin 7)      : Camera UART RX (default UART2_RX -> /dev/ttyS2)
#   - GP6 (Pin 9)      : Camera RESET GPIO -> forced to INPUT (Hi-Z) for safety
#   - GP7 (Pin 10)     : Mode/Trigger button -> INPUT (active-low)
#   - GP8 (Pin 11)     : Multi 1.8V level-shifter OE -> forced OUTPUT LOW (Hi-Z isolated)
#   - GP12/GP13 (16/17): Debug UART0 console -> STRICTLY UNTOUCHED
#
# Usage:
#   duo-pinmux-setup.sh [--dry-run] [--config FILE] [--status]
# ==============================================================================

set -eu

DRY_RUN=0
STATUS_ONLY=0
CONFIG_OVERRIDE=""

# Defaults (overridden by /etc/r5-duo.conf and /mnt/sd/r5-duo/r5-duo.conf)
UART_TX_PIN="GP4"
UART_TX_FUNC="UART2_TX"
UART_RX_PIN="GP5"
UART_RX_FUNC="UART2_RX"
UART_DEV="/dev/ttyS2"
RESET_PIN="GP6"
RESET_GPIO="375"
MODE_BUTTON_PIN="GP7"
MODE_BUTTON_GPIO="374"
MULTI_EN_PIN="GP8"
MULTI_EN_GPIO="373"
DUO_PINMUX_BIN="/usr/bin/duo-pinmux"
SD_DATA_DIR="/mnt/sd/r5-duo"
BOOT_DATA_DIR="/boot/r5-duo"

usage() {
    cat <<'EOF'
Usage: duo-pinmux-setup.sh [--dry-run] [--config FILE] [--status]

Options:
  --dry-run      Print pinmux and GPIO actions without touching hardware
  --config FILE  Use an explicit configuration file
  --status       Inspect current pinmux and GPIO direction/values
  -h, --help     Show this help message
EOF
}

log_msg() {
    printf '[duo-pinmux-setup] %s\n' "$1"
}

source_conf_file() {
    _scf_path="$1"
    [ -r "$_scf_path" ] || return 0
    _scf_tmp="/tmp/.r5-duo-pinmux-conf.$$"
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

# Safety guard: NEVER touch GP12/GP13 (UART0 debug console), /dev/ttyS0, or UART0 GPIOs.
assert_not_debug_uart() {
    pin_label="$1"
    pin_name="$2"
    case "$pin_name" in
        GP12|GP13|UART0_TX|UART0_RX)
            log_msg "ERROR: Refusing to modify ${pin_label}='${pin_name}' (GP12/GP13 are reserved for Debug UART0 console!)"
            exit 1
            ;;
    esac
}

assert_not_debug_uart_dev() {
    dev_path="$1"
    dev_base="$(basename "$dev_path" 2>/dev/null || printf '%s' "$dev_path")"
    case "$dev_base" in
        ttyS0|console)
            log_msg "ERROR: Refusing to use UART_DEV='${dev_path}' (reserved for Debug UART0 console!)"
            exit 1
            ;;
    esac
}

assert_not_debug_gpio_num() {
    gpio_label="$1"
    gpio_num="$2"
    case "$gpio_num" in
        ''|*[!0-9]*)
            log_msg "ERROR: Invalid numeric GPIO ${gpio_label}='${gpio_num}'"
            exit 1
            ;;
        496|497|508|509)
            log_msg "ERROR: Refusing to export ${gpio_label}=${gpio_num} (reserved for Debug UART0 console!)"
            exit 1
            ;;
    esac
}

find_pinmux_bin() {
    if [ -x "$DUO_PINMUX_BIN" ]; then
        printf '%s' "$DUO_PINMUX_BIN"
        return 0
    fi
    if command -v duo-pinmux >/dev/null 2>&1; then
        command -v duo-pinmux
        return 0
    fi
    printf ''
    return 1
}

apply_pinmux() {
    pin="$1"
    func="$2"
    pm_bin="$3"

    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would run: ${pm_bin:-duo-pinmux} -w ${pin}/${func}"
        return 0
    fi

    if [ -z "$pm_bin" ]; then
        log_msg "ERROR: duo-pinmux utility not found (checked '${DUO_PINMUX_BIN}' and PATH)"
        return 1
    fi

    log_msg "Configuring ${pin} -> ${func}"
    "$pm_bin" -w "${pin}/${func}"
}

export_gpio_input_hiz() {
    label="$1"
    gpio_num="$2"
    gdir="/sys/class/gpio/gpio${gpio_num}"

    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would export GPIO ${gpio_num} (${label}) and force direction=in (Hi-Z)"
        return 0
    fi

    if [ ! -d "$gdir" ]; then
        if [ -w /sys/class/gpio/export ]; then
            printf '%s' "$gpio_num" > /sys/class/gpio/export 2>/dev/null || true
        else
            log_msg "WARN: /sys/class/gpio/export not writable for ${label} (GPIO ${gpio_num})"
            return 1
        fi
    fi

    if [ -w "${gdir}/direction" ]; then
        # Always configure as input FIRST (never write 'high' or 'out') so
        # camera RESET stays Hi-Z and never drives 3.3V into the 1.8V Multi port.
        printf 'in' > "${gdir}/direction"
        log_msg "GPIO ${gpio_num} (${label}) set to direction=in (Hi-Z)"
    else
        log_msg "WARN: ${gdir}/direction not writable for ${label} (GPIO ${gpio_num})"
        return 1
    fi
}

export_gpio_output_low() {
    label="$1"
    gpio_num="$2"
    gdir="/sys/class/gpio/gpio${gpio_num}"

    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would export GPIO ${gpio_num} (${label}) and force direction=out value=0 (isolated)"
        return 0
    fi

    if [ ! -d "$gdir" ]; then
        if [ -w /sys/class/gpio/export ]; then
            printf '%s' "$gpio_num" > /sys/class/gpio/export 2>/dev/null || true
        else
            log_msg "WARN: /sys/class/gpio/export not writable for ${label} (GPIO ${gpio_num})"
            return 1
        fi
    fi

    if [ -w "${gdir}/direction" ]; then
        # Writing 'low' atomically sets direction=out, value=0 without a high glitch;
        # fall back to out + 0 if kernel sysfs rejects 'low'.
        if ! printf 'low' > "${gdir}/direction" 2>/dev/null; then
            printf 'out' > "${gdir}/direction"
            printf '0' > "${gdir}/value"
        fi
        log_msg "GPIO ${gpio_num} (${label}) set to direction=out value=0 (Hi-Z isolated)"
    else
        log_msg "WARN: ${gdir}/direction not writable for ${label} (GPIO ${gpio_num})"
        return 1
    fi
}

show_status() {
    pm_bin="$(find_pinmux_bin || true)"
    log_msg "Configured mapping: TX=${UART_TX_PIN}/${UART_TX_FUNC}, RX=${UART_RX_PIN}/${UART_RX_FUNC}, UART=${UART_DEV}, RESET=${RESET_PIN}(GPIO ${RESET_GPIO}), BUTTON=${MODE_BUTTON_PIN}(GPIO ${MODE_BUTTON_GPIO}), MULTI_EN=${MULTI_EN_PIN}(GPIO ${MULTI_EN_GPIO})"
    log_msg "Protected console pins: GP12/GP13 (UART0) — untouched"

    if [ -n "$pm_bin" ] && [ "$DRY_RUN" -eq 0 ]; then
        for pin in "$UART_TX_PIN" "$UART_RX_PIN" "$RESET_PIN" "$MODE_BUTTON_PIN" "$MULTI_EN_PIN"; do
            "$pm_bin" -r "$pin" 2>/dev/null || log_msg "Could not read pinmux for ${pin}"
        done
    else
        log_msg "duo-pinmux read skipped (dry-run or binary unavailable on host)"
    fi

    for pair in "RESET:${RESET_GPIO}" "BUTTON:${MODE_BUTTON_GPIO}" "MULTI_EN:${MULTI_EN_GPIO}"; do
        lbl="${pair%%:*}"
        num="${pair##*:}"
        gdir="/sys/class/gpio/gpio${num}"
        if [ -d "$gdir" ]; then
            dir="$(cat "${gdir}/direction" 2>/dev/null || printf '?')"
            val="$(cat "${gdir}/value" 2>/dev/null || printf '?')"
            log_msg "GPIO ${num} (${lbl}): direction=${dir} value=${val}"
        else
            log_msg "GPIO ${num} (${lbl}): unexported"
        fi
    done

    if [ -e "$UART_DEV" ]; then
        log_msg "UART device present: ${UART_DEV}"
    else
        log_msg "UART device not present: ${UART_DEV}"
    fi
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --dry-run)
            DRY_RUN=1
            shift
            ;;
        --status)
            STATUS_ONLY=1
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
        *)
            log_msg "ERROR: unknown argument: $1"
            usage
            exit 2
            ;;
    esac
done

load_config

# Enforce UART0 protection before doing anything
assert_not_debug_uart "UART_TX_PIN" "$UART_TX_PIN"
assert_not_debug_uart "UART_TX_FUNC" "$UART_TX_FUNC"
assert_not_debug_uart "UART_RX_PIN" "$UART_RX_PIN"
assert_not_debug_uart "UART_RX_FUNC" "$UART_RX_FUNC"
assert_not_debug_uart "RESET_PIN" "$RESET_PIN"
assert_not_debug_uart "MODE_BUTTON_PIN" "$MODE_BUTTON_PIN"
assert_not_debug_uart "MULTI_EN_PIN" "$MULTI_EN_PIN"
assert_not_debug_uart_dev "$UART_DEV"
assert_not_debug_gpio_num "RESET_GPIO" "$RESET_GPIO"
assert_not_debug_gpio_num "MODE_BUTTON_GPIO" "$MODE_BUTTON_GPIO"
assert_not_debug_gpio_num "MULTI_EN_GPIO" "$MULTI_EN_GPIO"

if [ "$STATUS_ONLY" -eq 1 ]; then
    show_status
    exit 0
fi

pm_bin="$(find_pinmux_bin || true)"

# 0. Force TXS0104EDR level-shifter OE (GP8) LOW first so 1.8V Multi stays Hi-Z
#    isolated while GP4/GP5/GP6 pinmux and directions are configured.
apply_pinmux "$MULTI_EN_PIN" "$MULTI_EN_PIN" "$pm_bin"
export_gpio_output_low "Multi Level-Shifter OE (${MULTI_EN_PIN})" "$MULTI_EN_GPIO"

# 1. Immediately ensure RESET pin (GP6) is GPIO + INPUT (Hi-Z) before UART setup
apply_pinmux "$RESET_PIN" "$RESET_PIN" "$pm_bin"
export_gpio_input_hiz "Camera RESET (${RESET_PIN})" "$RESET_GPIO"

# 2. Configure Mode/Trigger button (GP7) as GPIO + INPUT
apply_pinmux "$MODE_BUTTON_PIN" "$MODE_BUTTON_PIN" "$pm_bin"
export_gpio_input_hiz "Mode Button (${MODE_BUTTON_PIN})" "$MODE_BUTTON_GPIO"

# 3. Configure Camera UART TX/RX (GP4/GP5 -> UART2 or UART4)
apply_pinmux "$UART_TX_PIN" "$UART_TX_FUNC" "$pm_bin"
apply_pinmux "$UART_RX_PIN" "$UART_RX_FUNC" "$pm_bin"

# 4. Report UART device availability (non-fatal in dry-run)
if [ "$DRY_RUN" -eq 1 ]; then
    log_msg "[dry-run] would verify UART device node ${UART_DEV} (GP12/GP13 UART0 untouched)"
else
    if [ -c "$UART_DEV" ]; then
        log_msg "Pinmux setup complete; UART ready at ${UART_DEV} (GP12/GP13 untouched)"
    else
        log_msg "WARN: Pinmux configured, but ${UART_DEV} not found. Verify kernel DTB enables UART2/UART4."
    fi
fi
