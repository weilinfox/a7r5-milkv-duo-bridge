#!/bin/sh
# SPDX-License-Identifier: MIT
# ==============================================================================
# Milk-V Duo Online RootFS Partition Expander (duo-expand-rootfs.sh)
# ==============================================================================
# Expands the Milk-V Duo SD card root partition (/dev/mmcblk0p2 by default) to
# occupy remaining unallocated space on /dev/mmcblk0 using built-in `parted`,
# `partprobe`, and `resize2fs`.
#
# Intended for manual one-time invocation over SSH/console — never called
# automatically during camera backup runs to avoid modifying partition tables
# under unattended power loss.
#
# Usage:
#   duo-expand-rootfs.sh [--dry-run] [--status] [--disk /dev/mmcblk0] [--part 2]
# ==============================================================================

set -eu

DRY_RUN=0
STATUS_ONLY=0
DISK="/dev/mmcblk0"
PART_NUM="2"
MIN_GAP_SECTORS=65536  # 32 MiB in 512-byte sectors

usage() {
    cat <<'EOF'
Usage: duo-expand-rootfs.sh [OPTIONS]

Options:
  --disk DEV     Target SD card block device (default: /dev/mmcblk0)
  --part N       Partition number to expand (default: 2)
  --status       Print current disk/partition geometry and unallocated space only
  --dry-run      Print planned parted/resize2fs commands without modifying disk
  -h, --help     Show this help message
EOF
}

log_msg() {
    printf '[duo-expand-rootfs] %s\n' "$1"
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
        --disk)
            [ "$#" -ge 2 ] || { log_msg "ERROR: --disk requires a block device"; exit 2; }
            DISK="$2"
            shift 2
            ;;
        --part)
            [ "$#" -ge 2 ] || { log_msg "ERROR: --part requires a partition number"; exit 2; }
            PART_NUM="$2"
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

case "$PART_NUM" in
    ''|*[!0-9]*)
        log_msg "ERROR: invalid partition number '${PART_NUM}'"
        exit 2
        ;;
esac

DISK_BASE="$(basename "$DISK")"
case "$DISK_BASE" in
    mmcblk*|nvme*|loop*)
        PART_DEV="${DISK}p${PART_NUM}"
        PART_BASE="${DISK_BASE}p${PART_NUM}"
        ;;
    *)
        PART_DEV="${DISK}${PART_NUM}"
        PART_BASE="${DISK_BASE}${PART_NUM}"
        ;;
esac

if [ "$DRY_RUN" -eq 1 ]; then
    log_msg "[dry-run] Target disk=${DISK}, partition=${PART_DEV} (part ${PART_NUM})"
    if [ "$STATUS_ONLY" -eq 1 ]; then
        log_msg "[dry-run] Would inspect /sys/block/${DISK_BASE}/size and /sys/block/${DISK_BASE}/${PART_BASE}/{start,size}"
    else
        log_msg "[dry-run] Would run: parted -s ${DISK} resizepart ${PART_NUM} 100%"
        log_msg "[dry-run] Would run: partprobe ${DISK}"
        log_msg "[dry-run] Would run: resize2fs ${PART_DEV}"
        log_msg "[dry-run] Would run: df -h /"
    fi
    exit 0
fi

if [ "$(id -u)" -ne 0 ]; then
    log_msg "ERROR: must be run as root on Milk-V Duo"
    exit 1
fi

if [ ! -b "$DISK" ] || [ ! -b "$PART_DEV" ]; then
    log_msg "ERROR: block device not found (disk=${DISK}, part=${PART_DEV})"
    exit 1
fi

SYS_DISK="/sys/block/${DISK_BASE}"
SYS_PART="${SYS_DISK}/${PART_BASE}"

if [ ! -r "${SYS_DISK}/size" ] || [ ! -r "${SYS_PART}/start" ] || [ ! -r "${SYS_PART}/size" ]; then
    log_msg "ERROR: sysfs geometry missing under ${SYS_DISK}"
    exit 1
fi

DISK_SECTORS="$(cat "${SYS_DISK}/size")"
PART_START="$(cat "${SYS_PART}/start")"
PART_SECTORS="$(cat "${SYS_PART}/size")"
PART_END=$((PART_START + PART_SECTORS))
FREE_SECTORS=$((DISK_SECTORS - PART_END))

DISK_MIB=$((DISK_SECTORS / 2048))
PART_MIB=$((PART_SECTORS / 2048))
FREE_MIB=$((FREE_SECTORS / 2048))

log_msg "Disk ${DISK}: ${DISK_MIB} MiB (${DISK_SECTORS} sectors)"
log_msg "Partition ${PART_DEV}: ${PART_MIB} MiB (start=${PART_START}, sectors=${PART_SECTORS})"
log_msg "Unallocated space after ${PART_DEV}: ${FREE_MIB} MiB (${FREE_SECTORS} sectors)"

if [ "$STATUS_ONLY" -eq 1 ]; then
    df -h / 2>/dev/null || true
    exit 0
fi

if [ "$FREE_SECTORS" -lt "$MIN_GAP_SECTORS" ]; then
    log_msg "Partition ${PART_DEV} already spans available disk space (< 32 MiB unallocated). Nothing to do."
    df -h / 2>/dev/null || true
    exit 0
fi

if ! command -v parted >/dev/null 2>&1; then
    log_msg "ERROR: 'parted' not found in PATH"
    exit 1
fi
if ! command -v resize2fs >/dev/null 2>&1; then
    log_msg "ERROR: 'resize2fs' not found in PATH"
    exit 1
fi

log_msg "Expanding ${PART_DEV} to 100% of ${DISK}..."
if ! parted -s "$DISK" resizepart "$PART_NUM" 100%; then
    log_msg "parted -s returned non-zero (mounted partition prompt); retrying with non-interactive confirmation..."
    printf 'Yes\n' | parted ---pretend-input-tty "$DISK" resizepart "$PART_NUM" 100%
fi

if command -v partprobe >/dev/null 2>&1; then
    partprobe "$DISK" 2>/dev/null || true
fi

log_msg "Resizing ext4 filesystem on ${PART_DEV} online..."
resize2fs "$PART_DEV"
sync

log_msg "Online rootfs expansion complete:"
df -h /
