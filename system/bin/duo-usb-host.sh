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
#   duo-usb-host.sh [--dry-run] [--config FILE] <host|reset-host|device|status>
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
Usage: duo-usb-host.sh [--dry-run] [--config FILE] <host|reset-host|device|status>

Actions:
  host        Tear down RNDIS/NCM USB gadget and enable Milk-V Duo USB Host mode
  reset-host  Tear down stale gadget + unbind/rebind dwc2 Host controller (recovers HPRT0)
  device      Restore USB Device (RNDIS/NCM SSH at 192.168.42.1) mode
  status      Inspect OTG role, gadgets, enumerated USB devices, and usb0 state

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

has_bound_udc() {
    if [ -d "$GADGET_ROOT" ]; then
        for udc_file in "${GADGET_ROOT}"/*/UDC; do
            [ -r "$udc_file" ] || continue
            val="$(cat "$udc_file" 2>/dev/null | tr -d ' \t\r\n')"
            if [ -n "$val" ]; then
                return 0
            fi
        done
    fi
    for fn_file in /sys/class/udc/*/function; do
        [ -r "$fn_file" ] || continue
        val="$(cat "$fn_file" 2>/dev/null | tr -d ' \t\r\n')"
        if [ -n "$val" ]; then
            return 0
        fi
    done
    return 1
}

usb0_has_ipv4() {
    if command -v ip >/dev/null 2>&1; then
        ip -4 addr show dev usb0 2>/dev/null | grep -q 'inet ' && return 0
    fi
    if command -v ifconfig >/dev/null 2>&1; then
        ifconfig usb0 2>/dev/null | grep -Eq 'inet (addr:)?[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+' && return 0
    fi
    return 1
}

wait_boot_usb_settle() {
    # Wait briefly for S99user's background usb.sh/uhubon.sh/run_usb.sh boot hook
    # to finish so it cannot race with OTG role or gadget reconfiguration.
    wait_usb=0
    while [ "$wait_usb" -lt 5 ]; do
        bg_usb="$(ps 2>/dev/null | awk '$0 !~ /duo-usb-host/ && $0 !~ /awk/ && $0 ~ /(^|[ \/])(S99user|(usb|usb-ncm|usb-rndis|run_usb|uhubon)\.sh)([ ]|$)/ {print $1}' || true)"
        if [ -z "$bg_usb" ]; then
            break
        fi
        sleep 1
        wait_usb=$((wait_usb + 1))
    done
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

rebind_dwc2_host() {
    dwc2_drv="/sys/bus/platform/drivers/dwc2"
    dwc2_dev="4340000.usb"
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would unbind/bind ${dwc2_dev} on ${dwc2_drv} to restore Host HPRT0 VBUS power"
        return 0
    fi
    if [ -w "${dwc2_drv}/unbind" ] && [ -w "${dwc2_drv}/bind" ]; then
        log_msg "Rebinding ${dwc2_dev} to cleanly initialize USB Host root hub..."
        if [ -e "${dwc2_drv}/${dwc2_dev}" ]; then
            printf '%s\n' "$dwc2_dev" > "${dwc2_drv}/unbind" 2>/dev/null || true
            sleep 1
        fi
        printf '%s\n' "$dwc2_dev" > "${dwc2_drv}/bind" 2>/dev/null || true
        sleep 1
    fi
}

switch_to_host() {
    force_rebind="${1:-0}"
    log_msg "Switching Milk-V Duo USB subsystem to HOST mode..."

    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would wait for any in-flight boot usb.sh/run_usb.sh process to finish"
        log_msg "[dry-run] would tear down any bound configfs gadget (/etc/run_usb.sh stop + clear UDC)"
        if [ -x "$UHUBON_SCRIPT" ]; then
            log_msg "[dry-run] detected ${UHUBON_SCRIPT}; would run: ${UHUBON_SCRIPT} host"
        else
            log_msg "[dry-run] ${UHUBON_SCRIPT} not present; would write 'host' to ${OTG_ROLE_PROC}"
        fi
        if [ "$force_rebind" -eq 1 ]; then
            rebind_dwc2_host
        fi
        log_msg "[dry-run] would verify USB Host root hub in ${USB_DEVICES_DIR}/usb* (timeout ${USB_HOST_WAIT_SEC}s)"
        return 0
    fi

    wait_boot_usb_settle

    had_gadget=0
    if has_bound_udc; then
        had_gadget=1
    fi
    # Always tear down configfs-gadget BEFORE switching to host mode: Milk-V Duo's
    # /etc/uhubon.sh host does not stop /etc/run_usb.sh, leaving configfs-gadget
    # bound to dwc2 in host mode and wedging port power (HPRT0 PRTPWR=0).
    teardown_configfs_gadgets

    used_uhubon=0
    if [ -x "$UHUBON_SCRIPT" ]; then
        log_msg "Invoking Milk-V Duo official script: ${UHUBON_SCRIPT} host"
        if "$UHUBON_SCRIPT" host; then
            used_uhubon=1
        else
            log_msg "WARN: ${UHUBON_SCRIPT} host exited non-zero; falling back to manual OTG switch"
        fi
    fi

    cur_role="$(read_otg_role)"
    if { [ "$used_uhubon" -eq 0 ] || [ "$cur_role" != "host" ]; } && [ -w "$OTG_ROLE_PROC" ]; then
        log_msg "Writing 'host' to ${OTG_ROLE_PROC} (was '${cur_role}')"
        printf 'host\n' > "$OTG_ROLE_PROC"
    fi

    # If a gadget was bound or explicit reset-host was requested, rebind dwc2 so
    # HPRT0 comes up cleanly with PRTPWR=1 and High-Speed chirp enabled.
    if [ "$force_rebind" -eq 1 ] || [ "$had_gadget" -eq 1 ]; then
        rebind_dwc2_host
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
    log_msg "Ensuring Milk-V Duo USB subsystem is in DEVICE (RNDIS SSH) mode..."

    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would wait for any in-flight boot usb.sh/run_usb.sh process to finish"
        log_msg "[dry-run] would verify OTG role == device, UDC bound (/sys/class/udc/*/function), and usb0 UP with IPv4"
        if [ -x "$UHUBON_SCRIPT" ]; then
            log_msg "[dry-run] if not already bound, would run: ${UHUBON_SCRIPT} device and re-bind RNDIS/NCM gadget"
        else
            log_msg "[dry-run] if not already bound, would write 'device' to ${OTG_ROLE_PROC} and start /mnt/system/usb.sh or /etc/run_usb.sh"
        fi
        log_msg "[dry-run] SSH recovery expected on usb0 (default Milk-V Duo IP: 192.168.42.1)"
        return 0
    fi

    wait_boot_usb_settle

    cur_role="$(read_otg_role)"
    # On Milk-V Duo, /sys/kernel/config may not be mounted even when NCM/RNDIS
    # is already bound by S99user; treat otg_role=device + no host root hub +
    # usb0 IPv4 as already active so we never disrupt a live SSH link.
    if [ "$cur_role" = "device" ] && usb0_has_ipv4 && { has_bound_udc || ! has_usb_host_controller; }; then
        log_msg "USB Device (NCM/RNDIS) already active (otg_role=device, usb0 IPv4 present); keeping active link"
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

    cur_role="$(read_otg_role)"
    if { [ "$switched" -eq 0 ] || [ "$cur_role" != "device" ]; } && [ -w "$OTG_ROLE_PROC" ]; then
        log_msg "Writing 'device' to ${OTG_ROLE_PROC}"
        printf 'device\n' > "$OTG_ROLE_PROC"
        sleep 1
    fi

    # Never skip gadget bring-up just because a stale usb0 netdev still exists
    # after host mode; check actual UDC binding instead.
    # Prefer Milk-V Duo's native CDC-NCM (works on macOS + Linux + Windows 10/11)
    # before falling back to RNDIS.
    if ! has_bound_udc; then
        if [ -x /mnt/system/usb.sh ]; then
            log_msg "Starting /mnt/system/usb.sh to bind NCM/RNDIS gadget"
            /mnt/system/usb.sh || true
            sleep 1
        elif [ -x /mnt/system/usb-ncm.sh ]; then
            log_msg "Starting /mnt/system/usb-ncm.sh to bind CDC-NCM gadget"
            /mnt/system/usb-ncm.sh || true
            sleep 1
        elif [ -x /etc/usb-ncm.sh ]; then
            log_msg "Starting /etc/usb-ncm.sh to bind CDC-NCM gadget"
            /etc/usb-ncm.sh || true
            sleep 1
        elif [ -x /mnt/system/usb-rndis.sh ]; then
            log_msg "Starting /mnt/system/usb-rndis.sh to bind RNDIS gadget"
            /mnt/system/usb-rndis.sh || true
            sleep 1
        fi
    fi

    if ! has_bound_udc && [ -x /etc/run_usb.sh ]; then
        log_msg "UDC still unbound; resetting and starting /etc/run_usb.sh ncm (fallback rndis)"
        /etc/run_usb.sh stop 2>/dev/null || true
        if /etc/run_usb.sh probe ncm 2>/dev/null; then
            /etc/run_usb.sh start ncm 2>/dev/null || /etc/run_usb.sh start || true
        else
            /etc/run_usb.sh probe rndis || true
            /etc/run_usb.sh start rndis 2>/dev/null || /etc/run_usb.sh start || true
        fi
        sleep 1
    fi

    # Ensure usb0 link is UP and has 192.168.42.1/24 if DHCP/usb.sh did not assign it
    if ip link show usb0 >/dev/null 2>&1 || ifconfig usb0 >/dev/null 2>&1; then
        ip link set usb0 up 2>/dev/null || ifconfig usb0 up 2>/dev/null || true
        if ! usb0_has_ipv4; then
            log_msg "Assigning fallback Milk-V Duo IPv4 192.168.42.1/24 to usb0"
            ip addr add 192.168.42.1/24 dev usb0 2>/dev/null || ifconfig usb0 192.168.42.1 netmask 255.255.255.0 up 2>/dev/null || true
        fi
    fi

    if has_bound_udc; then
        log_msg "USB Device (NCM/RNDIS) active (OTG role: $(read_otg_role), UDC bound). SSH IP: 192.168.42.1."
    else
        log_msg "WARN: USB Device mode requested (OTG role: $(read_otg_role)) but UDC is not bound yet."
    fi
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

    for udc_dir in /sys/class/udc/*; do
        [ -d "$udc_dir" ] || continue
        udc_fn="$(cat "${udc_dir}/function" 2>/dev/null | tr -d '\r\n' || printf '')"
        udc_st="$(cat "${udc_dir}/state" 2>/dev/null | tr -d '\r\n' || printf 'unknown')"
        log_msg "UDC $(basename "$udc_dir"): function='${udc_fn:-unbound}' state='${udc_st}'"
    done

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
        host|reset-host|device|status)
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
        switch_to_host 0
        ;;
    reset-host)
        switch_to_host 1
        ;;
    device)
        switch_to_device
        ;;
    status)
        show_status
        ;;
esac
