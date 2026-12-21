#!/bin/sh
# SPDX-License-Identifier: MIT
# ==============================================================================
# Milk-V Duo System Scripts Verification Suite (verify-system-scripts.sh)
# ==============================================================================
# Validates:
#   1. POSIX /bin/sh syntax (`sh -n`) on every shell script & config file
#   2. Executable permissions on all scripts in bin/, init/, and deploy/
#   3. Absence of common non-POSIX bashisms (BusyBox ash compatibility)
#   4. Safety guard: duo-pinmux-setup.sh rejects modifying GP12/GP13 (UART0)
#   5. --dry-run execution of duo-pinmux-setup.sh, duo-usb-host.sh,
#      duo-led.sh, r5-duo-runner.sh, and install-to-duo.sh
# ==============================================================================

set -eu

SCRIPT_DIR="$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)"
SYSTEM_DIR="$(CDPATH='' cd -- "${SCRIPT_DIR}/.." && pwd)"
CONF_FILE="${SYSTEM_DIR}/init/r5-duo.conf"

PASS_COUNT=0
FAIL_COUNT=0

pass_check() {
    PASS_COUNT=$((PASS_COUNT + 1))
    printf '[PASS] %s\n' "$1"
}

fail_check() {
    FAIL_COUNT=$((FAIL_COUNT + 1))
    printf '[FAIL] %s\n' "$1" >&2
}

run_test() {
    label="$1"
    shift
    if "$@" >/dev/null 2>&1; then
        pass_check "$label"
    else
        fail_check "$label"
    fi
}

printf '=== Milk-V Duo System Scripts Verification ===\n'
printf 'System directory: %s\n\n' "$SYSTEM_DIR"

# 1. POSIX sh -n syntax checks on all shell files
ALL_SCRIPTS="
${SYSTEM_DIR}/init/r5-duo.conf
${SYSTEM_DIR}/init/auto.sh
${SYSTEM_DIR}/init/S99z-r5-duo-bridge
${SYSTEM_DIR}/bin/duo-pinmux-setup.sh
${SYSTEM_DIR}/bin/duo-usb-host.sh
${SYSTEM_DIR}/bin/duo-led.sh
${SYSTEM_DIR}/bin/duo-expand-rootfs.sh
${SYSTEM_DIR}/bin/r5-duo-runner.sh
${SYSTEM_DIR}/bin/r5-duo-fulldump.sh
${SYSTEM_DIR}/deploy/install-to-duo.sh
${SYSTEM_DIR}/deploy/verify-system-scripts.sh
"

for f in $ALL_SCRIPTS; do
    rel="${f#${SYSTEM_DIR}/}"
    if [ ! -f "$f" ]; then
        fail_check "file exists: ${rel}"
        continue
    fi
    if sh -n "$f" 2>/dev/null; then
        pass_check "sh -n syntax: ${rel}"
    else
        fail_check "sh -n syntax: ${rel}"
    fi
done

# 2. Executable permission checks
EXEC_SCRIPTS="
${SYSTEM_DIR}/init/auto.sh
${SYSTEM_DIR}/init/S99z-r5-duo-bridge
${SYSTEM_DIR}/bin/duo-pinmux-setup.sh
${SYSTEM_DIR}/bin/duo-usb-host.sh
${SYSTEM_DIR}/bin/duo-led.sh
${SYSTEM_DIR}/bin/duo-expand-rootfs.sh
${SYSTEM_DIR}/bin/r5-duo-runner.sh
${SYSTEM_DIR}/bin/r5-duo-fulldump.sh
${SYSTEM_DIR}/deploy/install-to-duo.sh
${SYSTEM_DIR}/deploy/verify-system-scripts.sh
"

for f in $EXEC_SCRIPTS; do
    rel="${f#${SYSTEM_DIR}/}"
    if [ -x "$f" ]; then
        pass_check "executable bit: ${rel}"
    else
        fail_check "executable bit: ${rel}"
    fi
done

# 3. Check for common non-POSIX bashisms (BusyBox ash safety)
BASHISM_OK=1
BASHISM_RE='^[[:space:]]*[^#].*([[:space:]][[]\[[[:space:]]|[<]<<|^[[:space:]]*function[[:space:]]+[A-Za-z_])'
for f in $ALL_SCRIPTS; do
    if grep -nE "$BASHISM_RE" "$f" >/dev/null 2>&1; then
        fail_check "no bashisms: ${f#${SYSTEM_DIR}/}"
        BASHISM_OK=0
    fi
done
if [ "$BASHISM_OK" -eq 1 ]; then
    pass_check "BusyBox ash POSIX check (no double-bracket / here-string / function bashisms)"
fi

# 4. Dry-run checks: duo-pinmux-setup.sh
run_test "duo-pinmux-setup.sh --dry-run" \
    "${SYSTEM_DIR}/bin/duo-pinmux-setup.sh" --dry-run --config "$CONF_FILE"
run_test "duo-pinmux-setup.sh --dry-run --status" \
    "${SYSTEM_DIR}/bin/duo-pinmux-setup.sh" --dry-run --status --config "$CONF_FILE"

# Negative safety check: ensure GP12 / UART0_TX (UART0 console) is strictly rejected
TMP_BAD_CONF="$(mktemp /tmp/r5-duo-badconf.XXXXXX)"
trap 'rm -f "$TMP_BAD_CONF"' EXIT INT TERM
cat "$CONF_FILE" > "$TMP_BAD_CONF"
printf '\nUART_TX_PIN="GP12"\n' >> "$TMP_BAD_CONF"
if "${SYSTEM_DIR}/bin/duo-pinmux-setup.sh" --dry-run --config "$TMP_BAD_CONF" >/dev/null 2>&1; then
    fail_check "duo-pinmux-setup.sh blocks GP12 UART0 modification"
else
    pass_check "duo-pinmux-setup.sh blocks GP12 UART0 modification"
fi
cat "$CONF_FILE" > "$TMP_BAD_CONF"
printf '\nUART_TX_FUNC="UART0_TX"\n' >> "$TMP_BAD_CONF"
if "${SYSTEM_DIR}/bin/duo-pinmux-setup.sh" --dry-run --config "$TMP_BAD_CONF" >/dev/null 2>&1; then
    fail_check "duo-pinmux-setup.sh blocks UART0_TX func override"
else
    pass_check "duo-pinmux-setup.sh blocks UART0_TX func override"
fi
cat "$CONF_FILE" > "$TMP_BAD_CONF"
printf '\nUART_DEV="/dev/ttyS0"\n' >> "$TMP_BAD_CONF"
if "${SYSTEM_DIR}/bin/duo-pinmux-setup.sh" --dry-run --config "$TMP_BAD_CONF" >/dev/null 2>&1; then
    fail_check "duo-pinmux-setup.sh blocks /dev/ttyS0 override"
else
    pass_check "duo-pinmux-setup.sh blocks /dev/ttyS0 override"
fi
cat "$CONF_FILE" > "$TMP_BAD_CONF"
printf '\nRESET_GPIO="496"\n' >> "$TMP_BAD_CONF"
if "${SYSTEM_DIR}/bin/duo-pinmux-setup.sh" --dry-run --config "$TMP_BAD_CONF" >/dev/null 2>&1; then
    fail_check "duo-pinmux-setup.sh blocks numeric UART0 GPIO 496"
else
    pass_check "duo-pinmux-setup.sh blocks numeric UART0 GPIO 496"
fi
cat "$CONF_FILE" > "$TMP_BAD_CONF"
printf '\nLED_GPIO="496"\n' >> "$TMP_BAD_CONF"
if "${SYSTEM_DIR}/bin/duo-led.sh" --dry-run --config "$TMP_BAD_CONF" status >/dev/null 2>&1; then
    fail_check "duo-led.sh blocks numeric UART0 GPIO 496"
else
    pass_check "duo-led.sh blocks numeric UART0 GPIO 496"
fi
cat "$CONF_FILE" > "$TMP_BAD_CONF"
printf '\nMULTI_EN_GPIO="496"\n' >> "$TMP_BAD_CONF"
if "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$TMP_BAD_CONF" --mode readonly --once >/dev/null 2>&1; then
    fail_check "r5-duo-runner.sh blocks MULTI_EN_GPIO=496"
else
    pass_check "r5-duo-runner.sh blocks MULTI_EN_GPIO=496"
fi
cat "$CONF_FILE" > "$TMP_BAD_CONF"
printf '\nUNLOCK_CODE="0x1234 bad"\n' >> "$TMP_BAD_CONF"
if "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$TMP_BAD_CONF" --mode readonly --once >/dev/null 2>&1; then
    fail_check "r5-duo-runner.sh rejects malformed UNLOCK_CODE"
else
    pass_check "r5-duo-runner.sh rejects malformed UNLOCK_CODE"
fi
# Positive safety check: Windows CRLF-formatted r5-duo.conf (FAT32 edit) must source cleanly
printf 'R5_MODE="readonly"\r\n\r\nENABLE_MODE_BUTTON="0"\r\nUNLOCK_CODE="0x12345678"\r\nPAYLOAD_SHA256="AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"\r\n' > "$TMP_BAD_CONF"
run_test "duo-pinmux-setup.sh accepts CRLF config" \
    "${SYSTEM_DIR}/bin/duo-pinmux-setup.sh" --dry-run --config "$TMP_BAD_CONF"
run_test "duo-led.sh accepts CRLF config" \
    "${SYSTEM_DIR}/bin/duo-led.sh" --dry-run --config "$TMP_BAD_CONF" status
run_test "duo-usb-host.sh accepts CRLF config" \
    "${SYSTEM_DIR}/bin/duo-usb-host.sh" --dry-run --config "$TMP_BAD_CONF" status
run_test "r5-duo-runner.sh accepts CRLF config + uppercase PAYLOAD_SHA256 + hex UNLOCK_CODE" \
    "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$TMP_BAD_CONF" --mode readonly --backend c --once
rm -f "$TMP_BAD_CONF"

# Negative safety check: explicit unreadable --config must fail instead of falling back
for s in duo-pinmux-setup.sh duo-led.sh duo-usb-host.sh r5-duo-runner.sh; do
    extra=""
    case "$s" in
        duo-led.sh) extra="status" ;;
        duo-usb-host.sh) extra="status" ;;
    esac
    # shellcheck disable=SC2086
    if "${SYSTEM_DIR}/bin/${s}" --dry-run --config /tmp/r5-duo-no-such-file.conf $extra >/dev/null 2>&1; then
        fail_check "${s} rejects unreadable --config"
    else
        pass_check "${s} rejects unreadable --config"
    fi
done

# 5. Dry-run checks: duo-usb-host.sh
for act in host reset-host device status; do
    run_test "duo-usb-host.sh --dry-run ${act}" \
        "${SYSTEM_DIR}/bin/duo-usb-host.sh" --dry-run --config "$CONF_FILE" "$act"
done

# 6. Dry-run checks: duo-led.sh
for pat in off on slow fast double err-payload err-space err-io error status; do
    run_test "duo-led.sh --dry-run ${pat}" \
        "${SYSTEM_DIR}/bin/duo-led.sh" --dry-run --config "$CONF_FILE" "$pat"
done

# 6b. Dry-run checks: duo-expand-rootfs.sh
run_test "duo-expand-rootfs.sh --dry-run" \
    "${SYSTEM_DIR}/bin/duo-expand-rootfs.sh" --dry-run
run_test "duo-expand-rootfs.sh --dry-run --auto" \
    "${SYSTEM_DIR}/bin/duo-expand-rootfs.sh" --dry-run --auto
run_test "duo-expand-rootfs.sh --dry-run --status" \
    "${SYSTEM_DIR}/bin/duo-expand-rootfs.sh" --dry-run --status

# 7. Dry-run checks: r5-duo-runner.sh (all safe modes & both backends)
run_test "r5-duo-runner.sh --dry-run --mode readonly --backend c --once" \
    "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$CONF_FILE" --mode readonly --backend c --once
run_test "r5-duo-runner.sh --dry-run --mode readonly --backend python --once" \
    "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$CONF_FILE" --mode readonly --backend python --once
run_test "r5-duo-runner.sh --dry-run --mode bridge --once" \
    "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$CONF_FILE" --mode bridge --once
run_test "r5-duo-runner.sh --dry-run --mode manual --once" \
    "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$CONF_FILE" --mode manual --once
run_test "r5-duo-fulldump.sh --dry-run" \
    "${SYSTEM_DIR}/bin/r5-duo-fulldump.sh" --dry-run --config "$CONF_FILE"

# Negative safety check: ensure any unsafe/flash mode is rejected
if "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$CONF_FILE" --mode flash --once >/dev/null 2>&1; then
    fail_check "r5-duo-runner.sh rejects unsafe 'flash' mode"
else
    pass_check "r5-duo-runner.sh rejects unsafe 'flash' mode"
fi

# 8. Dry-run checks: install-to-duo.sh (SSH, local rootfs, --no-payload, --bare-duo, --payload validation)
run_test "install-to-duo.sh --dry-run (SSH mode)" \
    "${SYSTEM_DIR}/deploy/install-to-duo.sh" --dry-run
run_test "install-to-duo.sh --dry-run --rootfs-dir /tmp/duo-rootfs --boot-dir /tmp/duo-boot" \
    "${SYSTEM_DIR}/deploy/install-to-duo.sh" --dry-run --rootfs-dir /tmp/duo-rootfs --boot-dir /tmp/duo-boot
run_test "install-to-duo.sh --dry-run --no-payload --bare-duo" \
    "${SYSTEM_DIR}/deploy/install-to-duo.sh" --dry-run --no-payload --bare-duo

TMP_PAY_DIR="$(mktemp -d /tmp/r5-duo-paytest.XXXXXX)"
printf '\000\000\000\024payload-test' > "${TMP_PAY_DIR}/good.bin"
printf '\177ELF\002\001\001\000' > "${TMP_PAY_DIR}/bad.elf"
dd if=/dev/zero of="${TMP_PAY_DIR}/big.bin" bs=1 count=65537 >/dev/null 2>&1

run_test "install-to-duo.sh --dry-run --payload <raw-bin>" \
    "${SYSTEM_DIR}/deploy/install-to-duo.sh" --dry-run --payload "${TMP_PAY_DIR}/good.bin"

if "${SYSTEM_DIR}/deploy/install-to-duo.sh" --dry-run --payload "${TMP_PAY_DIR}/bad.elf" >/dev/null 2>&1; then
    fail_check "install-to-duo.sh rejects ELF file passed to --payload"
else
    pass_check "install-to-duo.sh rejects ELF file passed to --payload"
fi

if "${SYSTEM_DIR}/deploy/install-to-duo.sh" --dry-run --payload "${TMP_PAY_DIR}/big.bin" >/dev/null 2>&1; then
    fail_check "install-to-duo.sh rejects >64 KiB file passed to --payload"
else
    pass_check "install-to-duo.sh rejects >64 KiB file passed to --payload"
fi

if "${SYSTEM_DIR}/bin/duo-usb-host.sh" --dry-run reset-host 2>&1 | grep -q 'unbind/bind'; then
    pass_check "duo-usb-host.sh --dry-run reset-host rebinds dwc2 host"
else
    fail_check "duo-usb-host.sh --dry-run reset-host rebinds dwc2 host"
fi

if "${SYSTEM_DIR}/bin/duo-usb-host.sh" --dry-run host 2>&1 | grep -q 'tear down any bound configfs gadget'; then
    pass_check "duo-usb-host.sh --dry-run host always tears down configfs gadget"
else
    fail_check "duo-usb-host.sh --dry-run host always tears down configfs gadget"
fi

if "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$CONF_FILE" --mode readonly --backend c --once 2>&1 | grep -q 'oem dumpkey'; then
    pass_check "r5-duo-runner.sh --dry-run includes oem dumpkey"
else
    fail_check "r5-duo-runner.sh --dry-run includes oem dumpkey"
fi
if "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$CONF_FILE" --mode readonly --backend c --once 2>&1 | grep -q 'cetus_ospi_nor.bin'; then
    pass_check "r5-duo-runner.sh --dry-run default BACKUP_SCOPE=full includes full camera dump"
else
    fail_check "r5-duo-runner.sh --dry-run default BACKUP_SCOPE=full includes full camera dump"
fi
if "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$CONF_FILE" --mode bridge --once 2>&1 | grep -q 'UDC bound'; then
    pass_check "r5-duo-runner.sh --mode bridge actively ensures USB Device (RNDIS) mode"
else
    fail_check "r5-duo-runner.sh --mode bridge actively ensures USB Device (RNDIS) mode"
fi
if "${SYSTEM_DIR}/bin/duo-usb-host.sh" --dry-run --config "$CONF_FILE" device 2>&1 | grep -q '/sys/class/udc'; then
    pass_check "duo-usb-host.sh device checks UDC binding instead of stale usb0 presence"
else
    fail_check "duo-usb-host.sh device checks UDC binding instead of stale usb0 presence"
fi
if grep -q 'probe ncm' "${SYSTEM_DIR}/bin/duo-usb-host.sh"; then
    pass_check "duo-usb-host.sh device prefers CDC-NCM (macOS/Linux/Win compatible) over RNDIS"
else
    fail_check "duo-usb-host.sh device prefers CDC-NCM (macOS/Linux/Win compatible) over RNDIS"
fi

# 9. Milestone 3a checks: R5_MODE="opengate" & install-to-duo.sh --mode opengate
if (
    R5_MODE=""
    # shellcheck disable=SC1090
    . "$CONF_FILE"
    [ "$R5_MODE" = "readonly" ]
); then
    pass_check "r5-duo.conf preserves R5_MODE=\"readonly\" as factory default"
else
    fail_check "r5-duo.conf preserves R5_MODE=\"readonly\" as factory default"
fi

TMP_OG_DIR="$(mktemp -d /tmp/r5-duo-ogtest.XXXXXX)"
trap 'rm -f "$TMP_BAD_CONF"; rm -rf "$TMP_PAY_DIR" "$TMP_OG_DIR"' EXIT INT TERM
mkdir -p "${TMP_OG_DIR}/boot"
printf '\000\000\000\024opengate-test' > "${TMP_OG_DIR}/opengate_mvp1.bin"
: > "${TMP_OG_DIR}/empty.bin"

# 9a. Valid opengate dry-run with explicit OPENGATE_PAYLOAD_PATH
OG_CONF="${TMP_OG_DIR}/og.conf"
cat "$CONF_FILE" > "$OG_CONF"
cat >> "$OG_CONF" <<EOF
R5_MODE="opengate"
UNLOCK_CODE="0x12345678"
OPENGATE_PAYLOAD_PATH="${TMP_OG_DIR}/opengate_mvp1.bin"
BOOT_DATA_DIR="${TMP_OG_DIR}/boot"
EOF

OG_OUT="$("${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$OG_CONF" --once 2>&1 || true)"
if "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$OG_CONF" --once >/dev/null 2>&1 && \
   printf '%s\n' "$OG_OUT" | grep -q -- '--no-wait-ready' && \
   printf '%s\n' "$OG_OUT" | grep -q -- '--transmit-start-ms 700' && \
   printf '%s\n' "$OG_OUT" | grep -q -- '--record-gap-ms 5' && \
   printf '%s\n' "$OG_OUT" | grep -q -- '--ready-timeout-ms 500' && \
   printf '%s\n' "$OG_OUT" | grep -q -- '--unlock-code 0x12345678' && \
   ! printf '%s\n' "$OG_OUT" | grep -q 'r5_fastboot_cli'; then
    pass_check "r5-duo-runner.sh --dry-run --mode opengate uses --no-wait-ready without fastboot/USB host"
else
    fail_check "r5-duo-runner.sh --dry-run --mode opengate uses --no-wait-ready without fastboot/USB host"
fi

# 9b. Fallback to /boot/r5-duo/opengate_mvp1.bin (${BOOT_DATA_DIR}/opengate_mvp1.bin)
cp "${TMP_OG_DIR}/opengate_mvp1.bin" "${TMP_OG_DIR}/boot/opengate_mvp1.bin"
OG_FB_CONF="${TMP_OG_DIR}/og_fb.conf"
cat "$CONF_FILE" > "$OG_FB_CONF"
cat >> "$OG_FB_CONF" <<EOF
R5_MODE="opengate"
UNLOCK_CODE="0x12345678"
OPENGATE_PAYLOAD_PATH="${TMP_OG_DIR}/missing_sd_payload.bin"
BOOT_DATA_DIR="${TMP_OG_DIR}/boot"
EOF

OG_FB_OUT="$("${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$OG_FB_CONF" --once 2>&1 || true)"
if "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$OG_FB_CONF" --once >/dev/null 2>&1 && \
   printf '%s\n' "$OG_FB_OUT" | grep -q "${TMP_OG_DIR}/boot/opengate_mvp1.bin"; then
    pass_check "r5-duo-runner.sh opengate falls back to BOOT_DATA_DIR/opengate_mvp1.bin"
else
    fail_check "r5-duo-runner.sh opengate falls back to BOOT_DATA_DIR/opengate_mvp1.bin"
fi

# 9c. Missing UNLOCK_CODE fail-safe in opengate mode
OG_NO_UL_CONF="${TMP_OG_DIR}/og_no_ul.conf"
cat "$CONF_FILE" > "$OG_NO_UL_CONF"
cat >> "$OG_NO_UL_CONF" <<EOF
R5_MODE="opengate"
UNLOCK_CODE=""
OPENGATE_PAYLOAD_PATH="${TMP_OG_DIR}/opengate_mvp1.bin"
EOF
if R5_UNLOCK_CODE="" "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$OG_NO_UL_CONF" --once >/dev/null 2>&1; then
    fail_check "r5-duo-runner.sh opengate rejects missing UNLOCK_CODE"
else
    pass_check "r5-duo-runner.sh opengate rejects missing UNLOCK_CODE"
fi

# 9d. Invalid UNLOCK_CODE fail-safe in opengate mode
OG_BAD_UL_CONF="${TMP_OG_DIR}/og_bad_ul.conf"
cat "$CONF_FILE" > "$OG_BAD_UL_CONF"
cat >> "$OG_BAD_UL_CONF" <<EOF
R5_MODE="opengate"
UNLOCK_CODE="not_hex_code"
OPENGATE_PAYLOAD_PATH="${TMP_OG_DIR}/opengate_mvp1.bin"
EOF
if "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$OG_BAD_UL_CONF" --once >/dev/null 2>&1; then
    fail_check "r5-duo-runner.sh opengate rejects invalid UNLOCK_CODE"
else
    pass_check "r5-duo-runner.sh opengate rejects invalid UNLOCK_CODE"
fi

# 9e. Empty payload fail-safe in opengate mode
OG_EMPTY_CONF="${TMP_OG_DIR}/og_empty.conf"
cat "$CONF_FILE" > "$OG_EMPTY_CONF"
cat >> "$OG_EMPTY_CONF" <<EOF
R5_MODE="opengate"
UNLOCK_CODE="0x12345678"
OPENGATE_PAYLOAD_PATH="${TMP_OG_DIR}/empty.bin"
BOOT_DATA_DIR="${TMP_OG_DIR}/boot-empty"
EOF
if "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$OG_EMPTY_CONF" --once >/dev/null 2>&1; then
    fail_check "r5-duo-runner.sh opengate rejects empty 0-byte payload"
else
    pass_check "r5-duo-runner.sh opengate rejects empty 0-byte payload"
fi

# 9f. OPENGATE_PAYLOAD_SHA256 mismatch fail-safe & valid match
OG_BAD_SHA_CONF="${TMP_OG_DIR}/og_bad_sha.conf"
cat "$CONF_FILE" > "$OG_BAD_SHA_CONF"
cat >> "$OG_BAD_SHA_CONF" <<EOF
R5_MODE="opengate"
UNLOCK_CODE="0x12345678"
OPENGATE_PAYLOAD_PATH="${TMP_OG_DIR}/opengate_mvp1.bin"
OPENGATE_PAYLOAD_SHA256="0000000000000000000000000000000000000000000000000000000000000000"
EOF
if "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$OG_BAD_SHA_CONF" --once >/dev/null 2>&1; then
    fail_check "r5-duo-runner.sh opengate rejects OPENGATE_PAYLOAD_SHA256 mismatch"
else
    pass_check "r5-duo-runner.sh opengate rejects OPENGATE_PAYLOAD_SHA256 mismatch"
fi

ACTUAL_OG_SHA=""
if command -v sha256sum >/dev/null 2>&1; then
    ACTUAL_OG_SHA="$(sha256sum "${TMP_OG_DIR}/opengate_mvp1.bin" | awk '{print $1}')"
elif command -v shasum >/dev/null 2>&1; then
    ACTUAL_OG_SHA="$(shasum -a 256 "${TMP_OG_DIR}/opengate_mvp1.bin" | awk '{print $1}')"
elif command -v openssl >/dev/null 2>&1; then
    ACTUAL_OG_SHA="$(openssl dgst -sha256 "${TMP_OG_DIR}/opengate_mvp1.bin" | awk '{print $NF}')"
fi
if [ -n "$ACTUAL_OG_SHA" ]; then
    OG_GOOD_SHA_CONF="${TMP_OG_DIR}/og_good_sha.conf"
    cat "$CONF_FILE" > "$OG_GOOD_SHA_CONF"
    cat >> "$OG_GOOD_SHA_CONF" <<EOF
R5_MODE="opengate"
UNLOCK_CODE="0x12345678"
OPENGATE_PAYLOAD_PATH="${TMP_OG_DIR}/opengate_mvp1.bin"
OPENGATE_PAYLOAD_SHA256="$(printf '%s' "$ACTUAL_OG_SHA" | tr 'a-f' 'A-F')"
EOF
    run_test "r5-duo-runner.sh opengate accepts matching uppercase OPENGATE_PAYLOAD_SHA256" \
        "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$OG_GOOD_SHA_CONF" --once
fi

# 9g. OPENGATE_WAIT_BUTTON=1 passes --wait-button --button-gpio and keeps MULTI_EN=0 during idle wait
OG_BTN_CONF="${TMP_OG_DIR}/og_btn.conf"
cat "$CONF_FILE" > "$OG_BTN_CONF"
cat >> "$OG_BTN_CONF" <<EOF
R5_MODE="opengate"
UNLOCK_CODE="0x12345678"
OPENGATE_PAYLOAD_PATH="${TMP_OG_DIR}/opengate_mvp1.bin"
OPENGATE_WAIT_BUTTON="1"
EOF
OG_BTN_OUT="$("${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$OG_BTN_CONF" --once 2>&1 || true)"
if "${SYSTEM_DIR}/bin/r5-duo-runner.sh" --dry-run --config "$OG_BTN_CONF" --once >/dev/null 2>&1 && \
   printf '%s\n' "$OG_BTN_OUT" | grep -q -- '--wait-button --button-gpio 374' && \
   ! printf '%s\n' "$OG_BTN_OUT" | grep -q 'would set MULTI_EN (GPIO 373) = 1' && \
   printf '%s\n' "$OG_BTN_OUT" | grep -q 'would set MULTI_EN (GPIO 373) = 0'; then
    pass_check "r5-duo-runner.sh opengate passes --wait-button and keeps MULTI_EN=0 before trigger"
else
    fail_check "r5-duo-runner.sh opengate passes --wait-button and keeps MULTI_EN=0 before trigger"
fi

# 9h. install-to-duo.sh --mode opengate, --mode readonly reset, & --opengate-payload checks
run_test "install-to-duo.sh --dry-run --mode opengate --opengate-payload <raw-bin> (SSH)" \
    "${SYSTEM_DIR}/deploy/install-to-duo.sh" --dry-run --mode opengate --opengate-payload "${TMP_PAY_DIR}/good.bin"
run_test "install-to-duo.sh --dry-run --mode opengate --opengate-payload <raw-bin> (local rootfs)" \
    "${SYSTEM_DIR}/deploy/install-to-duo.sh" --dry-run --rootfs-dir /tmp/duo-rootfs --boot-dir /tmp/duo-boot --mode opengate --opengate-payload "${TMP_PAY_DIR}/good.bin"

RO_RESET_LOCAL_OUT="$("${SYSTEM_DIR}/deploy/install-to-duo.sh" --dry-run --rootfs-dir /tmp/duo-rootfs --mode readonly --no-payload 2>&1 || true)"
RO_RESET_SSH_OUT="$("${SYSTEM_DIR}/deploy/install-to-duo.sh" --dry-run --mode readonly --no-payload 2>&1 || true)"
if printf '%s\n' "$RO_RESET_LOCAL_OUT" | grep -q 'would set R5_MODE="readonly"' && \
   printf '%s\n' "$RO_RESET_SSH_OUT" | grep -q 'R5_MODE="readonly"'; then
    pass_check "install-to-duo.sh --mode readonly explicitly resets R5_MODE=\"readonly\" (local rootfs & SSH)"
else
    fail_check "install-to-duo.sh --mode readonly explicitly resets R5_MODE=\"readonly\" (local rootfs & SSH)"
fi

if "${SYSTEM_DIR}/deploy/install-to-duo.sh" --dry-run --mode opengate --opengate-payload "${TMP_PAY_DIR}/bad.elf" >/dev/null 2>&1; then
    fail_check "install-to-duo.sh rejects ELF file passed to --opengate-payload"
else
    pass_check "install-to-duo.sh rejects ELF file passed to --opengate-payload"
fi

if "${SYSTEM_DIR}/deploy/install-to-duo.sh" --dry-run --mode opengate --opengate-payload "${TMP_PAY_DIR}/big.bin" >/dev/null 2>&1; then
    fail_check "install-to-duo.sh rejects >64 KiB file passed to --opengate-payload"
else
    pass_check "install-to-duo.sh rejects >64 KiB file passed to --opengate-payload"
fi

if "${SYSTEM_DIR}/deploy/install-to-duo.sh" --dry-run --mode bogus >/dev/null 2>&1; then
    fail_check "install-to-duo.sh rejects invalid --mode"
else
    pass_check "install-to-duo.sh rejects invalid --mode"
fi

rm -rf "$TMP_PAY_DIR" "$TMP_OG_DIR"

printf '\n=== Summary: %d passed, %d failed ===\n' "$PASS_COUNT" "$FAIL_COUNT"
if [ "$FAIL_COUNT" -ne 0 ]; then
    exit 1
fi
exit 0
