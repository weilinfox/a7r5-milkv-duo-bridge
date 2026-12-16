#!/bin/sh
# SPDX-License-Identifier: MIT
# ==============================================================================
# Milk-V Duo Automatic Online RootFS Expander (duo-expand-rootfs.sh)
# ==============================================================================
# Safely expands the Milk-V Duo SD card root partition (/dev/mmcblk0p2 by
# default) to occupy remaining unallocated space on /dev/mmcblk0 using the
# image's built-in `parted`, `partprobe`, and `resize2fs`.
#
# Designed to run automatically on boot before storage checks:
#   - Verifies the target partition is the LAST partition on the disk
#   - No-ops in milliseconds once unallocated space is below threshold (128 MiB
#     in --auto mode, 32 MiB in manual mode)
#   - Never deletes user files or touches other partitions
#
# Usage:
#   duo-expand-rootfs.sh [--auto] [--dry-run] [--status] [--disk DEV] [--part N]
# ==============================================================================

set -eu

DRY_RUN=0
STATUS_ONLY=0
AUTO_MODE=0
DISK="/dev/mmcblk0"
PART_NUM="2"
MIN_GAP_SECTORS=65536       # 32 MiB in manual mode
AUTO_MIN_GAP_SECTORS=262144 # 128 MiB in --auto mode

usage() {
    cat <<'EOF'
Usage: duo-expand-rootfs.sh [OPTIONS]

Options:
  --auto         Automatic boot-time mode (only expands when >= 128 MiB unallocated)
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
        --auto)
            AUTO_MODE=1
            shift
            ;;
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

THRESHOLD="$MIN_GAP_SECTORS"
if [ "$AUTO_MODE" -eq 1 ]; then
    THRESHOLD="$AUTO_MIN_GAP_SECTORS"
fi

if [ "$DRY_RUN" -eq 1 ]; then
    log_msg "[dry-run] Target disk=${DISK}, partition=${PART_DEV} (auto=${AUTO_MODE}, threshold=$((THRESHOLD / 2048)) MiB)"
    if [ "$STATUS_ONLY" -eq 1 ]; then
        log_msg "[dry-run] Would inspect /sys/block/${DISK_BASE}/size and /sys/block/${DISK_BASE}/${PART_BASE}/{start,size}"
    else
        log_msg "[dry-run] Would verify ${PART_DEV} is the last partition on ${DISK}"
        log_msg "[dry-run] Would run: parted -s ${DISK} resizepart ${PART_NUM} 100%"
        log_msg "[dry-run] Would run: partprobe ${DISK}"
        log_msg "[dry-run] Would run: resize2fs ${PART_DEV}"
    fi
    exit 0
fi

if [ "$(id -u)" -ne 0 ]; then
    log_msg "ERROR: must be run as root on Milk-V Duo"
    exit 1
fi

if [ ! -b "$DISK" ] || [ ! -b "$PART_DEV" ]; then
    if [ "$AUTO_MODE" -eq 1 ]; then
        return 0 2>/dev/null || exit 0
    fi
    log_msg "ERROR: block device not found (disk=${DISK}, part=${PART_DEV})"
    exit 1
fi

SYS_DISK="/sys/block/${DISK_BASE}"
SYS_PART="${SYS_DISK}/${PART_BASE}"

if [ ! -r "${SYS_DISK}/size" ] || [ ! -r "${SYS_PART}/start" ] || [ ! -r "${SYS_PART}/size" ]; then
    if [ "$AUTO_MODE" -eq 1 ]; then
        exit 0
    fi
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

# Safety check: ensure no other partition begins after PART_START
for pdir in "${SYS_DISK}/${DISK_BASE}"*; do
    [ -d "$pdir" ] || continue
    [ -r "${pdir}/start" ] || continue
    pname="$(basename "$pdir")"
    [ "$pname" = "$PART_BASE" ] && continue
    other_start="$(cat "${pdir}/start")"
    if [ "$other_start" -gt "$PART_START" ]; then
        log_msg "Skip expand: ${PART_DEV} is not the last partition (${pname} starts at sector ${other_start})"
        exit 0
    fi
done

if [ "$STATUS_ONLY" -eq 1 ]; then
    log_msg "Disk ${DISK}: ${DISK_MIB} MiB (${DISK_SECTORS} sectors)"
    log_msg "Partition ${PART_DEV}: ${PART_MIB} MiB (start=${PART_START}, sectors=${PART_SECTORS})"
    log_msg "Unallocated space after ${PART_DEV}: ${FREE_MIB} MiB (${FREE_SECTORS} sectors)"
    df -h / 2>/dev/null || true
    exit 0
fi

# Check whether the mounted ext4 filesystem is materially smaller than its partition
# (recovers cleanly if a prior boot ran `parted` but powered off before `resize2fs`).
# Note: `df -Pk` reports usable blocks excluding ext4 metadata (~2%-3.5% of partition
# size: ~600 MiB on 32 GB SD, ~2.5 GiB on 128 GB SD), so require BOTH >= 128 MiB AND
# >= 10% of the partition size before triggering an online `resize2fs` fast-path.
FS_TOTAL_KB="$(df -Pk "$PART_DEV" 2>/dev/null | awk 'NR==2 {print $2}' || true)"
case "$FS_TOTAL_KB" in
    ''|*[!0-9]*)
        FS_TOTAL_KB="$(df -Pk / 2>/dev/null | awk 'NR==2 {print $2}' || printf '0')"
        ;;
esac
case "$FS_TOTAL_KB" in
    ''|*[!0-9]*) FS_TOTAL_KB=0 ;;
esac
PART_KB=$((PART_SECTORS / 2))
FS_GAP_KB=$((PART_KB - FS_TOTAL_KB))
NEED_PART_EXPAND=0
NEED_FS_RESIZE=0

if [ "$FREE_SECTORS" -ge "$THRESHOLD" ]; then
    NEED_PART_EXPAND=1
    NEED_FS_RESIZE=1
elif [ "$FS_TOTAL_KB" -gt 0 ] && [ "$FS_GAP_KB" -ge 131072 ] && [ "$FS_GAP_KB" -ge $((PART_KB / 10)) ]; then
    # Filesystem lags partition by >= 128 MiB and >= 10% (interrupted resize2fs)
    NEED_FS_RESIZE=1
fi

if [ "$NEED_PART_EXPAND" -eq 0 ] && [ "$NEED_FS_RESIZE" -eq 0 ]; then
    if [ "$AUTO_MODE" -eq 0 ]; then
        log_msg "Partition ${PART_DEV} and filesystem already span available disk space (${FREE_MIB} MiB unallocated)."
        df -h / 2>/dev/null || true
    fi
    exit 0
fi

if [ "$NEED_PART_EXPAND" -eq 1 ]; then
    if ! command -v parted >/dev/null 2>&1; then
        log_msg "WARN: parted not installed; cannot expand partition ${PART_DEV}"
        exit 1
    fi
    log_msg "Detected ${FREE_MIB} MiB unallocated on ${DISK}; expanding ${PART_DEV} online..."
    if ! parted -s "$DISK" resizepart "$PART_NUM" 100%; then
        # Handle both mounted-partition prompt ("Yes") and GPT backup-header prompt ("Fix" then "Yes")
        if ! printf 'Yes\n' | parted ---pretend-input-tty "$DISK" resizepart "$PART_NUM" 100%; then
            printf 'Fix\nYes\n' | parted ---pretend-input-tty "$DISK" resizepart "$PART_NUM" 100%
        fi
    fi

    if command -v partprobe >/dev/null 2>&1; then
        partprobe "$DISK" 2>/dev/null || true
    fi
fi

if [ "$NEED_FS_RESIZE" -eq 1 ]; then
    if ! command -v resize2fs >/dev/null 2>&1; then
        log_msg "WARN: resize2fs not installed; cannot resize filesystem on ${PART_DEV}"
        exit 1
    fi
    log_msg "Resizing ext4 filesystem on ${PART_DEV} online..."
    resize2fs "$PART_DEV"
    sync
fi

log_msg "Online rootfs expansion complete (${DISK_MIB} MiB disk):"
df -h / 2>/dev/null || true
