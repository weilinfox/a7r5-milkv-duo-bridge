#!/bin/sh
# SPDX-License-Identifier: MIT
# ==============================================================================
# Milk-V Duo Deployment Installer (install-to-duo.sh)
# ==============================================================================
# Deploys compiled binaries, POSIX helper scripts, configuration, and autostart
# hooks to a Milk-V Duo (CV1800B / Duo 256M) via either:
#
#   1. SSH/SCP over Milk-V Duo default RNDIS USB networking (root@192.168.42.1)
#   2. Locally mounted Milk-V Duo SD card rootfs/boot directories
#      (--rootfs-dir DIR [--boot-dir DIR])
#
# Usage:
#   install-to-duo.sh [OPTIONS]
# ==============================================================================

set -eu

SCRIPT_DIR="$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)"
SYSTEM_DIR="$(CDPATH='' cd -- "${SCRIPT_DIR}/.." && pwd)"
REPO_ROOT="$(CDPATH='' cd -- "${SYSTEM_DIR}/.." && pwd)"

DRY_RUN=0
TARGET_HOST="root@192.168.42.1"
SSH_PORT="22"
ROOTFS_DIR=""
BOOT_DIR=""
FORCE_CONF=0
DISABLE_BLINK=1
REQUIRE_BINARIES=0
PAYLOAD_BIN=""
SKIP_PAYLOAD=0
BARE_DUO=0
DEPLOY_MODE="readonly"
MODE_EXPLICIT=0
OPENGATE_PAYLOAD_BIN=""
OPENGATE_REQUESTED=0

usage() {
    cat <<'EOF'
Usage: install-to-duo.sh [OPTIONS]

Deployment target (choose SSH or local rootfs):
  --host USER@IP       SSH target (default: root@192.168.42.1)
  --port PORT          SSH port (default: 22)
  --rootfs-dir DIR     Install into a locally mounted Milk-V Duo rootfs directory
  --boot-dir DIR       Optional mounted FAT boot/TF partition for r5-duo skeleton

Options:
  --repo-root DIR      Override project root directory
  --force-conf         Overwrite existing /etc/r5-duo.conf on target
  --keep-blink         Do not disable /mnt/system/blink.sh on target
  --payload FILE       Deploy explicit fastboot.bin payload (default: auto-detect camera-payload/build/fastboot.bin)
  --no-payload         Skip deploying fastboot.bin to /mnt/sd/r5-duo/fastboot.bin
  --mode MODE          Set R5_MODE in /etc/r5-duo.conf: readonly | opengate | bridge (default: readonly)
  --opengate-payload FILE
                       Deploy explicit opengate_mvp1.bin payload (auto-detected when --mode opengate)
  --bare-duo           Set ENABLE_MODE_BUTTON="0" in /etc/r5-duo.conf (for bare Milk-V Duo without carrier PCB pull-up)
  --require-binaries   Fail if duo_uart_boot, r5_fastboot_cli, or fastboot.bin are not built yet
  --dry-run            Show planned deployment actions without modifying target
  -h, --help           Show this help message
EOF
}

log_msg() {
    printf '[install-to-duo] %s\n' "$1"
}

find_binary() {
    bin_name="$1"
    shift
    for candidate in "$@"; do
        if [ -f "$candidate" ]; then
            printf '%s' "$candidate"
            return 0
        fi
    done
    printf ''
    return 1
}

check_riscv_binary() {
    bin_path="$1"
    [ -n "$bin_path" ] || return 0
    if command -v file >/dev/null 2>&1; then
        binfo="$(file -b "$bin_path" 2>/dev/null || true)"
        case "$binfo" in
            *RISC-V*|*riscv*)
                return 0
                ;;
            *)
                if [ "$DRY_RUN" -eq 1 ]; then
                    log_msg "WARN [dry-run]: ${bin_path} is not RISC-V (${binfo}); real deploy will refuse it"
                    return 0
                fi
                log_msg "ERROR: ${bin_path} is not a RISC-V binary (${binfo}). Cross-compile for riscv64-linux-musl first."
                exit 1
                ;;
        esac
    fi
    # Fallback when `file` is not installed: inspect ELF magic (7f 45 4c 46) and e_machine == 0xF3 (EM_RISCV)
    if command -v od >/dev/null 2>&1; then
        elf_sig="$(od -An -tx1 -N4 "$bin_path" 2>/dev/null | tr -d ' \n')"
        e_mach="$(od -An -tx1 -j18 -N2 "$bin_path" 2>/dev/null | tr -d ' \n')"
        if [ "$elf_sig" = "7f454c46" ] && [ "$e_mach" = "f300" ]; then
            return 0
        fi
        if [ "$DRY_RUN" -eq 1 ]; then
            log_msg "WARN [dry-run]: ${bin_path} ELF header is not RISC-V (sig=${elf_sig}, e_machine=${e_mach})"
            return 0
        fi
        log_msg "ERROR: ${bin_path} is not a RISC-V ELF binary (sig=${elf_sig}, e_machine=${e_mach})."
        exit 1
    fi
    return 0
}

run_cmd() {
    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] $*"
        return 0
    fi
    "$@"
}

deploy_local_rootfs() {
    if [ "$DRY_RUN" -eq 0 ] && [ ! -d "$ROOTFS_DIR" ]; then
        log_msg "ERROR: --rootfs-dir does not exist: ${ROOTFS_DIR}"
        exit 1
    fi

    log_msg "Deploying to local Milk-V Duo rootfs: ${ROOTFS_DIR}"

    run_cmd mkdir -p \
        "${ROOTFS_DIR}/opt/r5-duo/bin" \
        "${ROOTFS_DIR}/opt/r5-duo/python" \
        "${ROOTFS_DIR}/etc/init.d" \
        "${ROOTFS_DIR}/mnt/system" \
        "${ROOTFS_DIR}/mnt/sd/r5-duo/backups" \
        "${ROOTFS_DIR}/mnt/sd/r5-duo/logs"

    # System helper scripts
    for s in duo-pinmux-setup.sh duo-usb-host.sh duo-led.sh duo-expand-rootfs.sh r5-duo-runner.sh r5-duo-fulldump.sh; do
        run_cmd cp "${SYSTEM_DIR}/bin/${s}" "${ROOTFS_DIR}/opt/r5-duo/bin/${s}"
        run_cmd chmod 755 "${ROOTFS_DIR}/opt/r5-duo/bin/${s}"
    done

    # Compiled C binaries (if built)
    if [ -n "$UART_BOOT_BIN" ]; then
        run_cmd cp "$UART_BOOT_BIN" "${ROOTFS_DIR}/opt/r5-duo/bin/duo_uart_boot"
        run_cmd chmod 755 "${ROOTFS_DIR}/opt/r5-duo/bin/duo_uart_boot"
    fi
    if [ -n "$FASTBOOT_CLI_BIN" ]; then
        run_cmd cp "$FASTBOOT_CLI_BIN" "${ROOTFS_DIR}/opt/r5-duo/bin/r5_fastboot_cli"
        run_cmd chmod 755 "${ROOTFS_DIR}/opt/r5-duo/bin/r5_fastboot_cli"
    fi
    if [ -n "$PAYLOAD_BIN" ]; then
        run_cmd cp "$PAYLOAD_BIN" "${ROOTFS_DIR}/mnt/sd/r5-duo/fastboot.bin"
        run_cmd chmod 644 "${ROOTFS_DIR}/mnt/sd/r5-duo/fastboot.bin"
    fi
    if [ -n "$OPENGATE_PAYLOAD_BIN" ]; then
        run_cmd cp "$OPENGATE_PAYLOAD_BIN" "${ROOTFS_DIR}/mnt/sd/r5-duo/opengate_mvp1.bin"
        run_cmd chmod 644 "${ROOTFS_DIR}/mnt/sd/r5-duo/opengate_mvp1.bin"
    fi

    # Optional Python workflow scripts & config template
    if [ -d "${REPO_ROOT}/usb-fastboot/python" ]; then
        for pyf in "${REPO_ROOT}/usb-fastboot/python"/*.py; do
            [ -f "$pyf" ] || continue
            run_cmd cp "$pyf" "${ROOTFS_DIR}/opt/r5-duo/python/$(basename "$pyf")"
            run_cmd chmod 755 "${ROOTFS_DIR}/opt/r5-duo/python/$(basename "$pyf")"
        done
        if [ -f "${REPO_ROOT}/usb-fastboot/python/config.example.json" ]; then
            run_cmd cp "${REPO_ROOT}/usb-fastboot/python/config.example.json" "${ROOTFS_DIR}/opt/r5-duo/python/config.example.json"
            run_cmd chmod 644 "${ROOTFS_DIR}/opt/r5-duo/python/config.example.json"
        fi
    fi

    # Configuration template
    run_cmd cp "${SYSTEM_DIR}/init/r5-duo.conf" "${ROOTFS_DIR}/etc/r5-duo.conf.example"
    run_cmd chmod 644 "${ROOTFS_DIR}/etc/r5-duo.conf.example"
    if [ "$FORCE_CONF" -eq 1 ] || [ ! -f "${ROOTFS_DIR}/etc/r5-duo.conf" ]; then
        run_cmd cp "${SYSTEM_DIR}/init/r5-duo.conf" "${ROOTFS_DIR}/etc/r5-duo.conf"
        run_cmd chmod 644 "${ROOTFS_DIR}/etc/r5-duo.conf"
    else
        log_msg "Preserving existing ${ROOTFS_DIR}/etc/r5-duo.conf (use --force-conf to overwrite)"
    fi
    if [ "$MODE_EXPLICIT" -eq 1 ] || [ "$DEPLOY_MODE" != "readonly" ]; then
        if [ "$DRY_RUN" -eq 1 ]; then
            log_msg "[dry-run] would set R5_MODE=\"${DEPLOY_MODE}\" in ${ROOTFS_DIR}/etc/r5-duo.conf (--mode ${DEPLOY_MODE})"
        else
            sed "s/^R5_MODE=.*/R5_MODE=\"${DEPLOY_MODE}\"/" "${ROOTFS_DIR}/etc/r5-duo.conf" > "${ROOTFS_DIR}/etc/r5-duo.conf.tmp"
            mv "${ROOTFS_DIR}/etc/r5-duo.conf.tmp" "${ROOTFS_DIR}/etc/r5-duo.conf"
            chmod 644 "${ROOTFS_DIR}/etc/r5-duo.conf"
            log_msg "Configured R5_MODE=\"${DEPLOY_MODE}\" in ${ROOTFS_DIR}/etc/r5-duo.conf (--mode ${DEPLOY_MODE})"
        fi
    fi
    if [ "$BARE_DUO" -eq 1 ]; then
        if [ "$DRY_RUN" -eq 1 ]; then
            log_msg "[dry-run] would set ENABLE_MODE_BUTTON=\"0\" in ${ROOTFS_DIR}/etc/r5-duo.conf (--bare-duo)"
        else
            sed 's/^ENABLE_MODE_BUTTON=.*/ENABLE_MODE_BUTTON="0"/' "${ROOTFS_DIR}/etc/r5-duo.conf" > "${ROOTFS_DIR}/etc/r5-duo.conf.tmp"
            mv "${ROOTFS_DIR}/etc/r5-duo.conf.tmp" "${ROOTFS_DIR}/etc/r5-duo.conf"
            chmod 644 "${ROOTFS_DIR}/etc/r5-duo.conf"
            log_msg "Configured ENABLE_MODE_BUTTON=\"0\" in ${ROOTFS_DIR}/etc/r5-duo.conf (--bare-duo)"
        fi
    fi

    # SysVinit script (S99z-* sorts AFTER Milk-V Duo's S99user) & /mnt/system/auto.sh hook
    run_cmd cp "${SYSTEM_DIR}/init/S99z-r5-duo-bridge" "${ROOTFS_DIR}/etc/init.d/S99z-r5-duo-bridge"
    run_cmd chmod 755 "${ROOTFS_DIR}/etc/init.d/S99z-r5-duo-bridge"
    if [ -f "${ROOTFS_DIR}/etc/init.d/S99r5-duo-bridge" ]; then
        run_cmd rm -f "${ROOTFS_DIR}/etc/init.d/S99r5-duo-bridge"
    fi

    run_cmd cp "${SYSTEM_DIR}/init/auto.sh" "${ROOTFS_DIR}/mnt/system/auto.sh"
    run_cmd chmod 755 "${ROOTFS_DIR}/mnt/system/auto.sh"

    # Disable conflicting default Milk-V Duo blink.sh by renaming it:
    # S99user checks `[ -f /mnt/system/blink.sh ]` and sources it with `.`, so
    # `chmod -x` alone does NOT stop S99user from running it!
    if [ "$DISABLE_BLINK" -eq 1 ]; then
        if [ "$DRY_RUN" -eq 1 ]; then
            log_msg "[dry-run] would rename ${ROOTFS_DIR}/mnt/system/blink.sh -> blink.sh.disabled if present"
        elif [ -f "${ROOTFS_DIR}/mnt/system/blink.sh" ]; then
            run_cmd mv "${ROOTFS_DIR}/mnt/system/blink.sh" "${ROOTFS_DIR}/mnt/system/blink.sh.disabled"
            log_msg "Renamed ${ROOTFS_DIR}/mnt/system/blink.sh -> blink.sh.disabled (GPIO 440 LED conflict)"
        fi
    fi

    # Optional FAT boot / TF card partition layout (config/payload/LAST_STATUS.txt only;
    # ext4 backups/logs live under /mnt/sd/r5-duo/ on the rootfs partition)
    if [ -n "$BOOT_DIR" ]; then
        log_msg "Preparing TF card FAT32 r5-duo directory in --boot-dir: ${BOOT_DIR}"
        run_cmd mkdir -p "${BOOT_DIR}/r5-duo"
        run_cmd cp "${SYSTEM_DIR}/init/r5-duo.conf" "${BOOT_DIR}/r5-duo/r5-duo.conf.example"
        if [ -n "$PAYLOAD_BIN" ]; then
            run_cmd cp "$PAYLOAD_BIN" "${BOOT_DIR}/r5-duo/fastboot.bin"
        fi
        if [ -n "$OPENGATE_PAYLOAD_BIN" ]; then
            run_cmd cp "$OPENGATE_PAYLOAD_BIN" "${BOOT_DIR}/r5-duo/opengate_mvp1.bin"
        fi
    fi

    log_msg "Local rootfs deployment complete."
}

deploy_ssh() {
    log_msg "Deploying over single SSH stream to Milk-V Duo: ${TARGET_HOST} (port ${SSH_PORT})"

    if [ "$DRY_RUN" -eq 0 ]; then
        if ! command -v ssh >/dev/null 2>&1 || ! command -v tar >/dev/null 2>&1; then
            log_msg "ERROR: ssh and tar are required for network deployment."
            exit 1
        fi
    fi

    remote_cmd="set -e"
    remote_cmd="${remote_cmd}; if [ -x /etc/init.d/S99z-r5-duo-bridge ]; then /etc/init.d/S99z-r5-duo-bridge stop >/dev/null 2>&1 || true; fi"
    remote_cmd="${remote_cmd}; for pf in /var/run/r5-duo/service.pid /var/run/r5-duo/runner.lock /var/run/r5-duo/led.pid; do"
    remote_cmd="${remote_cmd} if [ -f \"\$pf\" ]; then p=\$(cat \"\$pf\" 2>/dev/null || true);"
    remote_cmd="${remote_cmd} case \"\$p\" in ''|*[!0-9]*) ;; *) if [ -r \"/proc/\$p/cmdline\" ] && tr '\\0' ' ' < \"/proc/\$p/cmdline\" 2>/dev/null | grep -Eq 'r5-duo-runner|duo-led'; then kill \"\$p\" 2>/dev/null || true; fi ;; esac;"
    remote_cmd="${remote_cmd} rm -f \"\$pf\"; fi; done"
    remote_cmd="${remote_cmd}; rmdir /var/run/r5-duo/runner.lock.d /var/run/r5-duo/start.lock 2>/dev/null || true"
    remote_cmd="${remote_cmd}; killall duo_uart_boot r5_fastboot_cli 2>/dev/null || true"
    remote_cmd="${remote_cmd}; rm -f /opt/r5-duo/bin/duo_uart_boot /opt/r5-duo/bin/r5_fastboot_cli /etc/init.d/S99r5-duo-bridge"
    remote_cmd="${remote_cmd}; mkdir -p /opt/r5-duo/bin /opt/r5-duo/python /etc/init.d /mnt/system /mnt/sd/r5-duo/backups /mnt/sd/r5-duo/logs"
    remote_cmd="${remote_cmd}; tar -C / -xof -"
    if [ "$FORCE_CONF" -eq 1 ]; then
        remote_cmd="${remote_cmd}; cp /etc/r5-duo.conf.example /etc/r5-duo.conf"
    else
        remote_cmd="${remote_cmd}; if [ ! -f /etc/r5-duo.conf ]; then cp /etc/r5-duo.conf.example /etc/r5-duo.conf; fi"
    fi
    if [ "$MODE_EXPLICIT" -eq 1 ] || [ "$DEPLOY_MODE" != "readonly" ]; then
        remote_cmd="${remote_cmd}; sed 's/^R5_MODE=.*/R5_MODE=\"${DEPLOY_MODE}\"/' /etc/r5-duo.conf > /etc/r5-duo.conf.tmp && mv /etc/r5-duo.conf.tmp /etc/r5-duo.conf"
    fi
    if [ "$BARE_DUO" -eq 1 ]; then
        remote_cmd="${remote_cmd}; sed 's/^ENABLE_MODE_BUTTON=.*/ENABLE_MODE_BUTTON=\"0\"/' /etc/r5-duo.conf > /etc/r5-duo.conf.tmp && mv /etc/r5-duo.conf.tmp /etc/r5-duo.conf"
    fi
    remote_cmd="${remote_cmd}; if [ -d /boot ] && [ -w /boot ]; then mkdir -p /boot/r5-duo && cp /etc/r5-duo.conf.example /boot/r5-duo/r5-duo.conf.example || true; fi"
    if [ -n "$PAYLOAD_BIN" ]; then
        remote_cmd="${remote_cmd}; if [ -d /boot ] && [ -w /boot ] && [ -f /mnt/sd/r5-duo/fastboot.bin ]; then mkdir -p /boot/r5-duo && cp /mnt/sd/r5-duo/fastboot.bin /boot/r5-duo/fastboot.bin || true; fi"
    fi
    if [ -n "$OPENGATE_PAYLOAD_BIN" ]; then
        remote_cmd="${remote_cmd}; if [ -d /boot ] && [ -w /boot ] && [ -f /mnt/sd/r5-duo/opengate_mvp1.bin ]; then mkdir -p /boot/r5-duo && cp /mnt/sd/r5-duo/opengate_mvp1.bin /boot/r5-duo/opengate_mvp1.bin || true; fi"
    fi
    remote_cmd="${remote_cmd}; chown -R 0:0 /opt/r5-duo /etc/r5-duo.conf /etc/r5-duo.conf.example /etc/init.d/S99z-r5-duo-bridge /mnt/system/auto.sh"
    remote_cmd="${remote_cmd}; chmod 755 /opt/r5-duo/bin/* /etc/init.d/S99z-r5-duo-bridge /mnt/system/auto.sh"
    remote_cmd="${remote_cmd}; chmod 644 /etc/r5-duo.conf /etc/r5-duo.conf.example"
    if [ "$DISABLE_BLINK" -eq 1 ]; then
        remote_cmd="${remote_cmd}; if [ -f /mnt/system/blink.sh ]; then mv /mnt/system/blink.sh /mnt/system/blink.sh.disabled; fi"
    fi
    remote_cmd="${remote_cmd}; if [ -w /sys/class/gpio/gpio373/value ]; then printf 0 > /sys/class/gpio/gpio373/value; fi"
    remote_cmd="${remote_cmd}; sync"

    if [ "$DRY_RUN" -eq 1 ]; then
        log_msg "[dry-run] would stage opt/, etc/, mnt/ into ustar tar and pipe once into:"
        log_msg "[dry-run] ssh -p ${SSH_PORT} ${TARGET_HOST} '${remote_cmd}'"
        return 0
    fi

    stage_dir="$(mktemp -d /tmp/r5-duo-stage.XXXXXX)"
    trap 'rm -rf "$stage_dir"' EXIT INT TERM

    mkdir -p \
        "${stage_dir}/opt/r5-duo/bin" \
        "${stage_dir}/opt/r5-duo/python" \
        "${stage_dir}/etc/init.d" \
        "${stage_dir}/mnt/system" \
        "${stage_dir}/mnt/sd/r5-duo"

    for s in duo-pinmux-setup.sh duo-usb-host.sh duo-led.sh duo-expand-rootfs.sh r5-duo-runner.sh r5-duo-fulldump.sh; do
        cp "${SYSTEM_DIR}/bin/${s}" "${stage_dir}/opt/r5-duo/bin/${s}"
        chmod 755 "${stage_dir}/opt/r5-duo/bin/${s}"
    done

    if [ -n "$UART_BOOT_BIN" ]; then
        cp "$UART_BOOT_BIN" "${stage_dir}/opt/r5-duo/bin/duo_uart_boot"
        chmod 755 "${stage_dir}/opt/r5-duo/bin/duo_uart_boot"
    fi
    if [ -n "$FASTBOOT_CLI_BIN" ]; then
        cp "$FASTBOOT_CLI_BIN" "${stage_dir}/opt/r5-duo/bin/r5_fastboot_cli"
        chmod 755 "${stage_dir}/opt/r5-duo/bin/r5_fastboot_cli"
    fi
    if [ -n "$PAYLOAD_BIN" ]; then
        cp "$PAYLOAD_BIN" "${stage_dir}/mnt/sd/r5-duo/fastboot.bin"
        chmod 644 "${stage_dir}/mnt/sd/r5-duo/fastboot.bin"
    fi
    if [ -n "$OPENGATE_PAYLOAD_BIN" ]; then
        cp "$OPENGATE_PAYLOAD_BIN" "${stage_dir}/mnt/sd/r5-duo/opengate_mvp1.bin"
        chmod 644 "${stage_dir}/mnt/sd/r5-duo/opengate_mvp1.bin"
    fi

    if [ -d "${REPO_ROOT}/usb-fastboot/python" ]; then
        for pyf in "${REPO_ROOT}/usb-fastboot/python"/*.py; do
            [ -f "$pyf" ] || continue
            cp "$pyf" "${stage_dir}/opt/r5-duo/python/$(basename "$pyf")"
            chmod 755 "${stage_dir}/opt/r5-duo/python/$(basename "$pyf")"
        done
        if [ -f "${REPO_ROOT}/usb-fastboot/python/config.example.json" ]; then
            cp "${REPO_ROOT}/usb-fastboot/python/config.example.json" "${stage_dir}/opt/r5-duo/python/config.example.json"
            chmod 644 "${stage_dir}/opt/r5-duo/python/config.example.json"
        fi
    fi

    cp "${SYSTEM_DIR}/init/r5-duo.conf" "${stage_dir}/etc/r5-duo.conf.example"
    chmod 644 "${stage_dir}/etc/r5-duo.conf.example"
    cp "${SYSTEM_DIR}/init/S99z-r5-duo-bridge" "${stage_dir}/etc/init.d/S99z-r5-duo-bridge"
    chmod 755 "${stage_dir}/etc/init.d/S99z-r5-duo-bridge"
    cp "${SYSTEM_DIR}/init/auto.sh" "${stage_dir}/mnt/system/auto.sh"
    chmod 755 "${stage_dir}/mnt/system/auto.sh"

    tar_file="${stage_dir}/payload.tar"
    set -- opt/r5-duo etc/r5-duo.conf.example etc/init.d/S99z-r5-duo-bridge mnt/system/auto.sh
    if [ -n "$PAYLOAD_BIN" ]; then
        set -- "$@" mnt/sd/r5-duo/fastboot.bin
    fi
    if [ -n "$OPENGATE_PAYLOAD_BIN" ]; then
        set -- "$@" mnt/sd/r5-duo/opengate_mvp1.bin
    fi
    if COPYFILE_DISABLE=1 tar --format=ustar -C "$stage_dir" -cf "$tar_file" "$@" 2>/dev/null; then
        :
    else
        COPYFILE_DISABLE=1 tar -C "$stage_dir" -cf "$tar_file" "$@"
    fi

    ssh -p "$SSH_PORT" "$TARGET_HOST" "$remote_cmd" < "$tar_file"

    rm -rf "$stage_dir"
    trap - EXIT INT TERM

    log_msg "SSH deployment to ${TARGET_HOST} complete."
}

# Parse arguments
while [ "$#" -gt 0 ]; do
    case "$1" in
        --dry-run)
            DRY_RUN=1
            shift
            ;;
        --host)
            [ "$#" -ge 2 ] || { log_msg "ERROR: --host requires an argument"; exit 2; }
            TARGET_HOST="$2"
            shift 2
            ;;
        --port)
            [ "$#" -ge 2 ] || { log_msg "ERROR: --port requires an argument"; exit 2; }
            SSH_PORT="$2"
            shift 2
            ;;
        --rootfs-dir)
            [ "$#" -ge 2 ] || { log_msg "ERROR: --rootfs-dir requires a directory"; exit 2; }
            ROOTFS_DIR="$2"
            shift 2
            ;;
        --boot-dir)
            [ "$#" -ge 2 ] || { log_msg "ERROR: --boot-dir requires a directory"; exit 2; }
            BOOT_DIR="$2"
            shift 2
            ;;
        --repo-root)
            [ "$#" -ge 2 ] || { log_msg "ERROR: --repo-root requires a directory"; exit 2; }
            REPO_ROOT="$2"
            shift 2
            ;;
        --force-conf)
            FORCE_CONF=1
            shift
            ;;
        --keep-blink)
            DISABLE_BLINK=0
            shift
            ;;
        --payload)
            [ "$#" -ge 2 ] || { log_msg "ERROR: --payload requires a file path"; exit 2; }
            PAYLOAD_BIN="$2"
            SKIP_PAYLOAD=0
            shift 2
            ;;
        --no-payload)
            PAYLOAD_BIN=""
            SKIP_PAYLOAD=1
            shift
            ;;
        --mode)
            [ "$#" -ge 2 ] || { log_msg "ERROR: --mode requires readonly|opengate|bridge"; exit 2; }
            case "$2" in
                readonly|opengate|bridge)
                    DEPLOY_MODE="$2"
                    MODE_EXPLICIT=1
                    ;;
                *)
                    log_msg "ERROR: invalid --mode '$2' (expected readonly, opengate, or bridge)"
                    exit 2
                    ;;
            esac
            shift 2
            ;;
        --opengate-payload)
            [ "$#" -ge 2 ] || { log_msg "ERROR: --opengate-payload requires a file path"; exit 2; }
            OPENGATE_PAYLOAD_BIN="$2"
            OPENGATE_REQUESTED=1
            shift 2
            ;;
        --bare-duo)
            BARE_DUO=1
            shift
            ;;
        --require-binaries)
            REQUIRE_BINARIES=1
            shift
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

# Locate compiled Milk-V Duo RISC-V binaries
UART_BOOT_BIN="$(find_binary duo_uart_boot \
    "${REPO_ROOT}/uart-boot/linux/duo_uart_boot" \
    "${REPO_ROOT}/uart-boot/linux/build/duo_uart_boot" \
    "${REPO_ROOT}/build/duo_uart_boot" || true)"

FASTBOOT_CLI_BIN="$(find_binary r5_fastboot_cli \
    "${REPO_ROOT}/usb-fastboot/c/r5_fastboot_cli" \
    "${REPO_ROOT}/usb-fastboot/c/build/r5_fastboot_cli" \
    "${REPO_ROOT}/build/r5_fastboot_cli" || true)"

if [ -n "$UART_BOOT_BIN" ]; then
    log_msg "Found duo_uart_boot binary: ${UART_BOOT_BIN}"
    check_riscv_binary "$UART_BOOT_BIN"
else
    log_msg "WARN: duo_uart_boot binary not found yet (build uart-boot/linux/ first)"
    if [ "$REQUIRE_BINARIES" -eq 1 ]; then
        exit 1
    fi
fi

if [ -n "$FASTBOOT_CLI_BIN" ]; then
    log_msg "Found r5_fastboot_cli binary: ${FASTBOOT_CLI_BIN}"
    check_riscv_binary "$FASTBOOT_CLI_BIN"
else
    log_msg "WARN: r5_fastboot_cli binary not found yet (build usb-fastboot/c/ first)"
    if [ "$REQUIRE_BINARIES" -eq 1 ]; then
        exit 1
    fi
fi

if [ "$SKIP_PAYLOAD" -eq 0 ] && [ -z "$PAYLOAD_BIN" ]; then
    PAYLOAD_BIN="$(find_binary fastboot.bin \
        "${REPO_ROOT}/camera-payload/build/fastboot.bin" \
        "${REPO_ROOT}/build/fastboot.bin" || true)"
fi

if [ "$SKIP_PAYLOAD" -eq 0 ]; then
    if [ -n "$PAYLOAD_BIN" ]; then
        if [ ! -s "$PAYLOAD_BIN" ]; then
            log_msg "ERROR: fastboot.bin payload is missing or empty: ${PAYLOAD_BIN}"
            exit 1
        fi
        psz="$(wc -c < "$PAYLOAD_BIN" | tr -d ' ')"
        if [ "$psz" -gt 65536 ]; then
            log_msg "ERROR: fastboot.bin payload (${psz} bytes) exceeds 64 KiB camera eSRAM!"
            exit 1
        fi
        if command -v od >/dev/null 2>&1; then
            pmagic="$(od -An -tx1 -N4 "$PAYLOAD_BIN" 2>/dev/null | tr -d ' \t\r\n')"
            if [ "$pmagic" = "7f454c46" ]; then
                log_msg "ERROR: --payload points to an ELF file (${PAYLOAD_BIN}); pass raw flat binary fastboot.bin instead!"
                exit 1
            fi
        fi
        log_msg "Found camera fastboot.bin payload: ${PAYLOAD_BIN} (${psz} bytes)"
    else
        log_msg "WARN: camera-payload/build/fastboot.bin not built yet (run: make build-fastboot)"
        if [ "$REQUIRE_BINARIES" -eq 1 ]; then
            exit 1
        fi
    fi
fi

if [ "$DEPLOY_MODE" = "opengate" ] || [ "$OPENGATE_REQUESTED" -eq 1 ]; then
    if [ -z "$OPENGATE_PAYLOAD_BIN" ]; then
        OPENGATE_PAYLOAD_BIN="$(find_binary opengate_mvp1.bin \
            "${REPO_ROOT}/camera-payload/build/opengate_mvp1.bin" \
            "${REPO_ROOT}/build/opengate_mvp1.bin" || true)"
    fi
    if [ -n "$OPENGATE_PAYLOAD_BIN" ]; then
        if [ ! -s "$OPENGATE_PAYLOAD_BIN" ]; then
            log_msg "ERROR: opengate_mvp1.bin payload is missing or empty: ${OPENGATE_PAYLOAD_BIN}"
            exit 1
        fi
        og_psz="$(wc -c < "$OPENGATE_PAYLOAD_BIN" | tr -d ' ')"
        if [ "$og_psz" -gt 65536 ]; then
            log_msg "ERROR: opengate_mvp1.bin payload (${og_psz} bytes) exceeds 64 KiB camera eSRAM!"
            exit 1
        fi
        if [ "$og_psz" -gt 7200 ]; then
            log_msg "WARN: opengate_mvp1.bin payload (${og_psz} bytes) exceeds 7200 B Cetus SPI 1st-boot window budget"
        fi
        if command -v od >/dev/null 2>&1; then
            og_magic="$(od -An -tx1 -N4 "$OPENGATE_PAYLOAD_BIN" 2>/dev/null | tr -d ' \t\r\n')"
            if [ "$og_magic" = "7f454c46" ]; then
                log_msg "ERROR: --opengate-payload points to an ELF file (${OPENGATE_PAYLOAD_BIN}); pass raw flat binary opengate_mvp1.bin instead!"
                exit 1
            fi
        fi
        log_msg "Found camera opengate_mvp1.bin payload: ${OPENGATE_PAYLOAD_BIN} (${og_psz} bytes)"
    else
        log_msg "WARN: camera-payload/build/opengate_mvp1.bin not built yet (run: make build-opengate)"
        if [ "$REQUIRE_BINARIES" -eq 1 ]; then
            exit 1
        fi
    fi
fi

if [ -n "$ROOTFS_DIR" ]; then
    deploy_local_rootfs
else
    deploy_ssh
fi

if [ "$DEPLOY_MODE" = "opengate" ]; then
    if [ -n "$OPENGATE_PAYLOAD_BIN" ]; then
        log_msg "Configured R5_MODE=\"opengate\" and deployed opengate_mvp1.bin to /mnt/sd/r5-duo/opengate_mvp1.bin (and /boot/r5-duo/opengate_mvp1.bin if writable). Ensure UNLOCK_CODE is set in /boot/r5-duo/r5-duo.conf."
    else
        log_msg "Configured R5_MODE=\"opengate\". NEXT STEP: Build with 'make build-opengate' and copy camera-payload/build/opengate_mvp1.bin to /boot/r5-duo/opengate_mvp1.bin (plus UNLOCK_CODE in /boot/r5-duo/r5-duo.conf)."
    fi
elif [ -n "$PAYLOAD_BIN" ]; then
    log_msg "Deployed fastboot.bin to /mnt/sd/r5-duo/fastboot.bin (and /boot/r5-duo/fastboot.bin if writable). Milk-V Duo is ready for standalone standby/backup."
else
    log_msg "NEXT STEP: Build and deploy camera payload with 'make build-fastboot' then re-run install-to-duo.sh."
fi
