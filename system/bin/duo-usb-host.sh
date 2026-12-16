#!/bin/sh
# SPDX-License-Identifier: MIT
# ==============================================================================
# Milk-V Duo USB Mode Switcher (USB Host <-> USB Device RNDIS SSH)
# ==============================================================================
# Safely transitions Milk-V Duo (CV1800B / Duo 256M) between:
#   - host   : Tears down USB Device gadget (RNDIS/NCM), switches dwc2 OTG role
#              to Host via /etc/uhubon.sh or /proc/cviusb/otg_role, and verifies
#              a USB Host root hub appears in /sys/bus/usb/devices/.
#   - device : Switches back to USB Device (RNDIS/NCM SSH at 192.168.42.1) for
#              recovery, file transfer, or debugging.
#   - status : Displays current OTG role, configfs gadgets, USB bus devices,
#              Sony A7R V Fastboot detection (18d1:4ee0), and usb0 IP state.
#
# Usage:
#   duo-usb-host.sh [--dry-run] [--config FILE] <host|device|status>
# ==============================================================================

set -eu

DRY_RUN=0
CONFIG_OVERRIDE=""
ACTION=""

# Defaults (overridden by /etc/r5-duo.conf and /mnt/sd/r5-duo/r5-duo.conf)
FASTBOOT_USB_VID="18d1"
FASTBOOT_USB_PID="4ee0"
USB_HOST_WAIT_SEC="8"
SD_DATA_DIR="/mnt/sd/r5-duo"

OTG_ROLE_PROC="/proc/cviusb/otg_role"
UHUBON_SCRIPT="/etc/uhubon.sh"
GADGET_ROOT="/sys/kernel/config/usb_gadget"
USB_DEVICES_DIR="/sys/bus/usb/devices"

usage() {
    cat <<'EOF'
Usage: duo-usb-host.sh [--dry-run] [--config FILE] <host|device|status>

Actions:
  host    Tear down RNDIS/NCM USB gadget and enable Milk-V Duo USB Host mode
  device  Restore USB Device (RNDIS/NCM SSH at 192.168.42.1) mode
  status  Inspect OTG role, gadgets, enumerated USB devices, and usb0 state

Options:
  --dry-run      Print actions without modifying USB role or gadgets
  --config FILE  Load configuration from an explicit file
  -h, --help     Show this help message
EOF
}

log_msg() {
    printf '[duo-usb-host] %s\n' "$1"
}

source_conf_file() {
    _scf_path="$1"
    [ -r "$_scf_path" ] || return 0
    _scf_tmp="/tmp/.r5-duo-usb-conf.$$"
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
        source_conf_file "${BOOT_DATA_DIR:-/boot/r5-duo}/r5-duo.conf"
    fi
}

read_otg_role() {
    if [ -r "$OTG_ROLE_PROC" ]; then
        cat "$OTG_ROLE_PROC" 2>/dev/null | tr -d '\r\n'
    else
        printf 'unavailable'
    fi
}

has_usb_host_controller() {
    if [ ! -d "$USB_DEVICES_DIR" ]; then
        return 1
    fi
    for dev in "${USB_DEVICES_DIR}"/usb*; do
        if [ -e "$dev" ]; then
            return 0
        fi
    done
    return 1
}

teardown_configfs_gadgets() {
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would bring down usb0 and unbind/remove gadgets under ${GADGET_ROOT}"
        return 0
    fi

    # Stop DHCP daemons bound to usb0 and bring usb0 interface down cleanly
    if ip link show usb0 >/dev/null 2>&1; then
        ip link set usb0 down 2>/dev/null || ifconfig usb0 down 2>/dev/null || true
    elif ifconfig usb0 >/dev/null 2>&1; then
        ifconfig usb0 down 2>/dev/null || true
    fi

    # Stop official Milk-V Duo run_usb.sh gadget if present
    if [ -x /etc/run_usb.sh ]; then
        /etc/run_usb.sh stop 2>/dev/null || true
    fi

    if [ ! -d "$GADGET_ROOT" ]; then
        return 0
    fi

    for g in "${GADGET_ROOT}"/*; do
        [ -d "$g" ] || continue
        log_msg "Unbinding configfs gadget: ${g}"
        if [ -w "${g}/UDC" ]; then
            printf '' > "${g}/UDC" 2>/dev/null || true
        fi

        # Remove os_desc / config symlinks first
        for cfg in "${g}"/configs/*; do
            [ -d "$cfg" ] || continue
            for link in "${cfg}"/*; do
                if [ -L "$link" ]; then
                    rm -f "$link" 2>/dev/null || true
                fi
            done
            for sdir in "${cfg}"/strings/*; do
                [ -d "$sdir" ] && rmdir "$sdir" 2>/dev/null || true
            done
            rmdir "$cfg" 2>/dev/null || true
        done

        for fn in "${g}"/functions/*; do
            [ -d "$fn" ] && rmdir "$fn" 2>/dev/null || true
        done
        for sdir in "${g}"/strings/*; do
            [ -d "$sdir" ] && rmdir "$sdir" 2>/dev/null || true
        done
        rmdir "$g" 2>/dev/null || true
    done
}

switch_to_host() {
    log_msg "Switching Milk-V Duo USB subsystem to HOST mode..."

    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would wait for any in-flight boot usb.sh/run_usb.sh process to finish"
        if [ -x "$UHUBON_SCRIPT" ]; then
            log_msg "[dry-run] detected ${UHUBON_SCRIPT}; would run: ${UHUBON_SCRIPT} host"
        else
            log_msg "[dry-run] ${UHUBON_SCRIPT} not present; would tear down ${GADGET_ROOT} and write 'host' to ${OTG_ROLE_PROC}"
        fi
        log_msg "[dry-run] would verify USB Host root hub in ${USB_DEVICES_DIR}/usb* (timeout ${USB_HOST_WAIT_SEC}s)"
        return 0
    fi

    # Wait briefly for S99user's background usb.sh/uhubon.sh/run_usb.sh boot hook
    # to finish so it cannot race and flip /proc/cviusb/otg_role back to 'device'.
    # Note: S99user sources `. /mnt/system/usb.sh &` in a forked subshell whose
    # cmdline remains `/bin/sh /etc/init.d/S99user start` until it spawns uhubon.sh.
    wait_usb=0
    while [ "$wait_usb" -lt 5 ]; do
        bg_usb="$(ps 2>/dev/null | awk '$0 !~ /duo-usb-host/ && $0 !~ /awk/ && $0 ~ /(^|[ \/])(S99user|(usb|usb-ncm|usb-rndis|run_usb|uhubon)\.sh)([ ]|$)/ {print $1}' || true)"
        if [ -z "$bg_usb" ]; then
            break
        fi
        sleep 1
        wait_usb=$((wait_usb + 1))
    done

    used_uhubon=0
    if [ -x "$UHUBON_SCRIPT" ]; then
        log_msg "Invoking Milk-V Duo official script: ${UHUBON_SCRIPT} host"
        if "$UHUBON_SCRIPT" host; then
            used_uhubon=1
        else
            log_msg "WARN: ${UHUBON_SCRIPT} host exited non-zero; falling back to manual gadget teardown + OTG switch"
        fi
    fi

    if [ "$used_uhubon" -eq 0 ]; then
        teardown_configfs_gadgets
        if [ -w "$OTG_ROLE_PROC" ]; then
            log_msg "Writing 'host' to ${OTG_ROLE_PROC}"
            printf 'host\n' > "$OTG_ROLE_PROC"
        else
            log_msg "WARN: ${OTG_ROLE_PROC} not writable; checking if host controller is already active"
        fi
    else
        # Double-check role after uhubon.sh in case uhubon only tore down hub/gadget
        cur_role="$(read_otg_role)"
        if [ "$cur_role" != "host" ] && [ -w "$OTG_ROLE_PROC" ]; then
            log_msg "OTG role is '${cur_role}'; writing 'host' to ${OTG_ROLE_PROC}"
            printf 'host\n' > "$OTG_ROLE_PROC"
        fi
    fi

    # Wait for USB Host root hub enumeration in /sys/bus/usb/devices/
    elapsed=0
    while [ "$elapsed" -lt "$USB_HOST_WAIT_SEC" ]; do
        if has_usb_host_controller; then
            log_msg "USB Host controller active:"
            for dev in "${USB_DEVICES_DIR}"/usb*; do
                [ -e "$dev" ] || continue
                prod="$(cat "${dev}/product" 2>/dev/null || printf 'USB Root Hub')"
                log_msg "  - $(basename "$dev"): ${prod}"
            done
            return 0
        fi
        sleep 1
        elapsed=$((elapsed + 1))
    done

    log_msg "ERROR: Timed out after ${USB_HOST_WAIT_SEC}s waiting for USB Host root hub in ${USB_DEVICES_DIR}"
    log_msg "HINT: Ensure Milk-V Duo is connected via USB-A Host / IOB board (or OTG Host cable with 5V VBUS supplied)."
    return 1
}

switch_to_device() {
    log_msg "Switching Milk-V Duo USB subsystem to DEVICE (RNDIS SSH) mode..."

    if [ "$DRY_RUN" -eq 1 ]; then
        if [ -x "$UHUBON_SCRIPT" ]; then
            log_msg "[dry-run] would run: ${UHUBON_SCRIPT} device"
        else
            log_msg "[dry-run] would write 'device' to ${OTG_ROLE_PROC} and run Milk-V Duo USB device gadget script (/mnt/system/usb.sh or /mnt/system/usb-rndis.sh or /etc/run_usb.sh)"
        fi
        log_msg "[dry-run] SSH recovery expected on usb0 (default Milk-V Duo IP: 192.168.42.1)"
        return 0
    fi

    switched=0
    if [ -x "$UHUBON_SCRIPT" ]; then
        log_msg "Invoking Milk-V Duo official script: ${UHUBON_SCRIPT} device"
        if "$UHUBON_SCRIPT" device; then
            switched=1
        else
            log_msg "WARN: ${UHUBON_SCRIPT} device failed; attempting manual OTG role switch"
        fi
    fi

    if [ "$switched" -eq 0 ] && [ -w "$OTG_ROLE_PROC" ]; then
        log_msg "Writing 'device' to ${OTG_ROLE_PROC}"
        printf 'device\n' > "$OTG_ROLE_PROC"
        sleep 1
    fi

    # Bring up Milk-V Duo NCM/RNDIS gadget if usb0 is not already up.
    # Prefer /mnt/system/usb.sh first so images configured for usb-ncm.sh keep NCM.
    if ! ifconfig usb0 >/dev/null 2>&1 && ! ip link show usb0 >/dev/null 2>&1; then
        if [ -x /mnt/system/usb.sh ]; then
            log_msg "Starting /mnt/system/usb.sh"
            /mnt/system/usb.sh || true
        elif [ -x /mnt/system/usb-rndis.sh ]; then
            log_msg "Starting /mnt/system/usb-rndis.sh"
            /mnt/system/usb-rndis.sh || true
        elif [ -x /etc/run_usb.sh ]; then
            log_msg "Starting /etc/run_usb.sh probe rndis && start"
            /etc/run_usb.sh probe rndis || true
            /etc/run_usb.sh start || true
        else
            log_msg "WARN: No USB gadget startup script found (/mnt/system/usb.sh, /mnt/system/usb-rndis.sh, /etc/run_usb.sh)"
        fi
    fi

    log_msg "USB Device mode requested (OTG role: $(read_otg_role)). SSH recovery IP is typically 192.168.42.1."
}

show_status() {
    log_msg "OTG role (${OTG_ROLE_PROC}): $(read_otg_role)"
    if [ -x "$UHUBON_SCRIPT" ]; then
        log_msg "Milk-V Duo uhubon script: present (${UHUBON_SCRIPT})"
    else
        log_msg "Milk-V Duo uhubon script: not found (${UHUBON_SCRIPT})"
    fi

    if [ -d "$GADGET_ROOT" ]; then
        found_gadget=0
        for g in "${GADGET_ROOT}"/*; do
            [ -d "$g" ] || continue
            found_gadget=1
            udc="$(cat "${g}/UDC" 2>/dev/null || printf '')"
            log_msg "Active configfs gadget: $(basename "$g") (UDC='${udc:-unbound}')"
        done
        if [ "$found_gadget" -eq 0 ]; then
            log_msg "Configfs USB gadgets: none"
        fi
    else
        log_msg "Configfs USB gadgets: ${GADGET_ROOT} not mounted"
    fi

    if [ -d "$USB_DEVICES_DIR" ]; then
        found_usb=0
        found_fastboot=0
        for dev in "${USB_DEVICES_DIR}"/*; do
            [ -d "$dev" ] || continue
            [ -r "${dev}/idVendor" ] || continue
            vid="$(cat "${dev}/idVendor" 2>/dev/null | tr -d '\r\n')"
            pid="$(cat "${dev}/idProduct" 2>/dev/null | tr -d '\r\n')"
            prod="$(cat "${dev}/product" 2>/dev/null | tr -d '\r\n' || true)"
            found_usb=1
            log_msg "USB device $(basename "$dev"): ${vid}:${pid} (${prod:-unknown})"
            if [ "$vid" = "$FASTBOOT_USB_VID" ] && [ "$pid" = "$FASTBOOT_USB_PID" ]; then
                found_fastboot=1
            fi
        done
        if [ "$found_usb" -eq 0 ]; then
            log_msg "USB bus devices: none enumerated"
        fi
        if [ "$found_fastboot" -eq 1 ]; then
            log_msg "Camera Fastboot target DETECTED (${FASTBOOT_USB_VID}:${FASTBOOT_USB_PID})"
        fi
    else
        log_msg "USB bus devices: ${USB_DEVICES_DIR} unavailable"
    fi

    if command -v ip >/dev/null 2>&1 && ip addr show usb0 >/dev/null 2>&1; then
        uip="$(ip -4 addr show usb0 2>/dev/null | awk '/inet / {print $2}' | head -n 1 || true)"
        log_msg "usb0 interface: present (IPv4=${uip:-none})"
    elif command -v ifconfig >/dev/null 2>&1 && ifconfig usb0 >/dev/null 2>&1; then
        log_msg "usb0 interface: present"
    else
        log_msg "usb0 interface: absent"
    fi
}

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
        host|device|status)
            ACTION="$1"
            shift
            ;;
        *)
            log_msg "ERROR: unknown argument: $1"
            usage
            exit 2
            ;;
    esac
done

if [ -z "$ACTION" ]; then
    usage
    exit 2
fi

load_config

case "$ACTION" in
    host)
        switch_to_host
        ;;
    device)
        switch_to_device
        ;;
    status)
        show_status
        ;;
esac
