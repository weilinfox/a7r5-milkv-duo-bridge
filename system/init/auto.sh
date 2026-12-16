#!/bin/sh
# SPDX-License-Identifier: MIT
# ==============================================================================
# /mnt/system/auto.sh — Official Milk-V Duo User Autostart Hook
# ==============================================================================
# Invoked automatically at boot by Milk-V Duo's official Buildroot init system.
#
# Responsibilities:
#   1. Stop/disable conflicting default Milk-V Duo /mnt/system/blink.sh so it
#      cannot fight over onboard Blue LED GPIO 440 (XGPIOC24).
#   2. Ensure /mnt/sd/r5-duo directory exists if TF card storage is mounted.
#   3. Start /etc/init.d/S99z-r5-duo-bridge (idempotent if SysVinit already ran it).
# ==============================================================================

INIT_SCRIPT="/etc/init.d/S99z-r5-duo-bridge"
AUTO_LOG="/var/log/r5-duo-autostart.log"

log_auto() {
    printf '[auto.sh] %s\n' "$1" >> "$AUTO_LOG" 2>/dev/null || true
}

# 1. Stop any standalone running default Milk-V Duo blink.sh process (conflicts with GPIO 440)
blink_pids="$(ps 2>/dev/null | awk '$0 !~ /sh -c/ && $0 ~ /(^|[ \/])blink\.sh([ ]|$)/ {print $1}' || true)"
if [ -n "$blink_pids" ]; then
    log_auto "Stopping conflicting /mnt/system/blink.sh (pids: ${blink_pids})"
    for pid in $blink_pids; do
        if [ "$pid" != "$$" ] && [ "$pid" != "${PPID:-0}" ]; then
            kill "$pid" 2>/dev/null || true
        fi
    done
fi

# Prevent default blink.sh from being re-launched on future boots
# (S99user tests `[ -f /mnt/system/blink.sh ]` and sources it with `.`, so it must be renamed)
if [ -f /mnt/system/blink.sh ]; then
    log_auto "Renaming /mnt/system/blink.sh -> blink.sh.disabled to avoid GPIO 440 conflict"
    mv /mnt/system/blink.sh /mnt/system/blink.sh.disabled 2>/dev/null || true
fi

# 2. Ensure TF card data folder skeleton exists when /mnt/sd is writable
if [ -d /mnt/sd ] && [ -w /mnt/sd ]; then
    mkdir -p /mnt/sd/r5-duo/backups /mnt/sd/r5-duo/logs 2>/dev/null || true
fi

# 3. Launch the Sony A7R V bridge service (safe if already started by /etc/init.d)
if [ -x "$INIT_SCRIPT" ]; then
    if "$INIT_SCRIPT" status >/dev/null 2>&1; then
        log_auto "Service already active via SysVinit; no duplicate start needed."
    else
        log_auto "Starting ${INIT_SCRIPT}..."
        "$INIT_SCRIPT" start >> "$AUTO_LOG" 2>&1
    fi
else
    log_auto "ERROR: ${INIT_SCRIPT} not found or not executable."
fi
