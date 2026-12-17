#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
#
# Portions (BK4 container parser, FAT12 reader, FL2/FL3 slot inspection, and
# Darwin watchdog check) are derived from sony-a7r5-custom-firmware
# (MIT License, Copyright (c) 2026 Hearts-Ace and R5 firmware research contributors)
# and reference ma1co/Sony-PMCA-RE (MIT License). See THIRD_PARTY_NOTICES.md.
"""Milk-V Duo (CV1800B / Duo 256M) Sony A7R V Fastboot Workflow Orchestrator.

Zero third-party dependencies (Python 3 standard library only).

Subcommands:
  backup     (Default safe mode) UART inject -> wait for 18d1:4ee0 -> read-only
             dumps (nflasha2 logical/raw, partition table, BootROM) + oem darwin
             watchdog check -> backup_manifest.json -> reboot.
  inspect    Offline FAT12 + BK4 bank & FL2/FL3 slot inspector for nflasha2.logical.img.
  selfcheck  Offline self-test of allowlist, watchdog parser, config validation,
             and synthetic FAT12+BK4 slot parsing.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import datetime
import hashlib
import json
import mmap
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import time
from typing import Any


NFLASHA2_SIZE = 20971520       # 20 MiB (0xa000 sectors * 512)
NFLASHA2_START_SECTOR = 0xC000
NFLASHA2_RAW_DUMP_CMD = "oem partition dump nflasha 0xc000 0xa000"
PARTITION_TABLE_DUMP_CMD = "oem partition dump nflasha 0 0x80"

EXPECTED_BK4_OFFSETS = (0x0, 0xEF000)
BACKUP_FILES = ("/backup.bin", "/backup.bak")

# Six FL2 / FL3 LOOK property IDs in nflasha2 BK4 bank 0
FL_SLOTS: dict[int, dict[str, Any]] = {
    0x02CF0B69: {"name": "slot_02cf0b69", "target": 0x0A, "look": "FL2"},
    0x02CF0B6F: {"name": "slot_02cf0b6f", "target": 0x0B, "look": "FL3"},
    0x02CF0B93: {"name": "slot_02cf0b93", "target": 0x0A, "look": "FL2"},
    0x02CF0B95: {"name": "slot_02cf0b95", "target": 0x0B, "look": "FL3"},
    0x02CF0B97: {"name": "slot_02cf0b97", "target": 0x0A, "look": "FL2"},
    0x02CF0B99: {"name": "slot_02cf0b99", "target": 0x0B, "look": "FL3"},
}

DEFAULT_CONFIG: dict[str, Any] = {
    "uart_boot_bin": "/opt/r5-duo/bin/duo_uart_boot",
    "uart_device": "/dev/ttyS2",
    "reset_gpio": 375,
    "multi_en_gpio": 373,
    "uart_backend": "linux",
    "fastboot_payload": "/mnt/sd/r5-duo/fastboot.bin",
    "fastboot_payload_sha256": "",
    "unlock_code": "",
    "fastboot_cli_bin": "/opt/r5-duo/bin/r5_fastboot_cli",
    "usb_wait_timeout_ms": 15000,
    "usb_transfer_timeout_ms": 5000,
    "backup_root": "/mnt/sd/r5-duo/backups",
    "watchdog_samples": 1,
    "watchdog_interval_sec": 5,
}


class WorkflowError(RuntimeError):
    """Raised when a safety, protocol, or verification invariant fails."""


def require(condition: bool, message: str) -> None:
    if not condition:
        raise WorkflowError(message)


def utc_now() -> str:
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def dual_hash_file(path: Path) -> tuple[str, str]:
    h256 = hashlib.sha256()
    h512 = hashlib.sha512()
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h256.update(chunk)
            h512.update(chunk)
    return h256.hexdigest(), h512.hexdigest()


def atomic_write_json(path: Path, obj: Any) -> None:
    tmp = path.with_suffix(path.suffix + ".tmp")
    text = json.dumps(obj, indent=2, ensure_ascii=False) + "\n"
    fd = os.open(str(tmp), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    try:
        os.write(fd, text.encode("utf-8"))
        os.fsync(fd)
    finally:
        os.close(fd)
    tmp.replace(path)


# ---- Safety Allowlist & Config Validation ----


def is_fastboot_command_allowed(arg: str, write_slots: bool = False) -> bool:
    """Mirror of C fb_command_allowed() for defense-in-depth before CLI invocation."""
    if not isinstance(arg, str) or not arg or len(arg) > 4096:
        return False
    if any(ord(c) < 0x20 or ord(c) == 0x7F for c in arg):
        return False

    if not write_slots:
        return (
            (arg.startswith("getvar:") and len(arg) > 7)
            or arg in (
                "oem help",
                "oem partition",
                "oem cetus",
                "oem cetus dumpbrom",
                "oem cetus dumpnor",
                "oem darwin",
                "oem dumpbrom",
                "oem dumpkey",
                "reboot",
            )
            or (arg.startswith("oem cetus dumpnor:") and len(arg) > 18)
            or arg.startswith("oem partition dump nflasha")
            or (arg.startswith("upload:") and len(arg) > 7)
        )

    return (
        (arg.startswith("getvar:") and len(arg) > 7)
        or arg in (
            "oem partition",
            "oem darwin",
            "oem partition dump nflasha2",
            "oem partition dump nflasha 0 0x80",
            "oem partition dump nflasha 0xc000 0xa000",
            "oem dumpbrom",
            "oem dumpkey",
            "flash:nflasha2",
            "reboot",
        )
        or (arg.startswith("upload:") and len(arg) > 7)
        or (arg.startswith("download:") and len(arg) > 9)
    )


def validate_config(cfg: dict[str, Any]) -> dict[str, Any]:
    require(isinstance(cfg, dict), "Config root must be a JSON object")
    merged = dict(DEFAULT_CONFIG)
    merged.update(cfg)

    for str_key in (
        "uart_boot_bin",
        "uart_device",
        "fastboot_payload",
        "fastboot_cli_bin",
        "backup_root",
    ):
        require(isinstance(merged[str_key], str), f"Config key '{str_key}' must be a string")

    sha_pin = merged.get("fastboot_payload_sha256", "")
    require(isinstance(sha_pin, str), "Config key 'fastboot_payload_sha256' must be a string")
    if sha_pin:
        require(
            bool(re.fullmatch(r"[0-9a-f]{64}", sha_pin)),
            "Config key 'fastboot_payload_sha256' must be 64 lowercase hex chars",
        )

    unlock_code = merged.get("unlock_code", "")
    require(isinstance(unlock_code, str), "Config key 'unlock_code' must be a string")
    if unlock_code:
        try:
            uval = int(unlock_code, 0)
        except ValueError as exc:
            raise WorkflowError(f"Invalid unlock_code: {unlock_code}") from exc
        require(0 <= uval <= 0xFFFFFFFF, "Config key 'unlock_code' out of u32 range")

    require(
        merged.get("uart_backend") in ("linux", "rtos", "dry-run"),
        "Config key 'uart_backend' must be one of linux, rtos, dry-run",
    )

    for int_key, lo, hi in (
        ("reset_gpio", 0, 1024),
        ("multi_en_gpio", -1, 1024),
        ("usb_wait_timeout_ms", 0, 300000),
        ("usb_transfer_timeout_ms", 500, 120000),
        ("watchdog_samples", 1, 10),
        ("watchdog_interval_sec", 0, 60),
    ):
        val = merged[int_key]
        require(
            isinstance(val, int) and not isinstance(val, bool) and lo <= val <= hi,
            f"Config key '{int_key}' must be an integer in [{lo}, {hi}]",
        )

    return merged


# ---- 'oem darwin' Watchdog Parser ----


def parse_darwin_watchdog(output: str) -> dict[str, Any]:
    """Parse 'oem darwin' output and enforce quiescent watchdog invariants."""
    counters = re.findall(r"INFOcounters @200026fc:\s*((?:[0-9a-fA-F]{2}\s*){4})", output)
    reloads = re.findall(r"INFOreloads\s+@2000003c:\s*((?:[0-9a-fA-F]{2}\s*){3})", output)
    require(len(counters) == 1 and len(reloads) == 1, "Unrecognized watchdog status")

    c = bytes.fromhex(counters[0])
    r = bytes.fromhex(reloads[0])
    require(
        c in (b"\xff" * 4, b"\x00" * 4),
        f"Active/unknown watchdog counters ({c.hex()}); refusing unsafe state",
    )
    require(
        all(x in (0, 10) for x in r),
        f"Unrecognized watchdog reload state ({r.hex()})",
    )
    return {
        "counters_hex": c.hex(),
        "reloads_hex": r.hex(),
        "interpretation": "disabled" if c == b"\xff" * 4 else "zero_requires_stability_check",
    }


def check_watchdog_stability(samples: list[dict[str, Any]]) -> bool:
    """Verify repeated watchdog samples are quiescent and unchanged across observations."""
    if not samples:
        return False
    first = samples[0]
    for s in samples[1:]:
        if s["counters_hex"] != first["counters_hex"] or s["reloads_hex"] != first["reloads_hex"]:
            return False
    if first["interpretation"] == "zero_requires_stability_check" and len(samples) < 2:
        return False
    return True


# ---- Self-contained Read-Only BK4 Bank Parser ----


class BK4Error(ValueError):
    """Malformed or unsupported BK4 data."""


@dataclass(frozen=True)
class BK4Property:
    property_id: int
    attributes: int
    bank_offset: int
    relative_offset: int
    capacity: int
    data: bytes

    @property
    def file_offset(self) -> int:
        return self.bank_offset + self.relative_offset


class BK4Bank:
    HEADER_SIZE = 0x100
    ENTRY_SIZE = 6

    def __init__(self, data: bytes | memoryview, offset: int = 0) -> None:
        mv = memoryview(data)
        if offset < 0 or offset + self.HEADER_SIZE > len(mv):
            raise BK4Error("Truncated bank header or invalid bank offset")
        if mv[offset + 12 : offset + 16] != b"BK4\0":
            raise BK4Error("Not a BK4 bank")
        ns, np, start, size, checksum = struct.unpack_from("<5I", mv, offset + 0x10)
        table_end = self.HEADER_SIZE + self.ENTRY_SIZE * (ns + np)
        end = start + size
        if start < table_end or end > len(mv) - offset:
            raise BK4Error("Invalid table/data extent")
        self.data = mv[offset : offset + end]
        # Chunked checksum over memoryview avoids multi-MiB slice copies on ~30 MiB Duo RAM
        calculated = sum(self.data[:0x20])
        pos = 0x24
        while pos < end:
            nxt = min(pos + 65536, end)
            calculated += sum(self.data[pos:nxt])
            pos = nxt
        if calculated != checksum:
            raise BK4Error("Wrong BK4 checksum")
        self.offset = offset
        self.size = end
        self.num_subsystems = ns
        self.num_properties = np
        self.data_offset = start
        self.checksum = checksum
        self.property_table = self.HEADER_SIZE + ns * self.ENTRY_SIZE
        self.subsystems: list[tuple[int, int]] = []
        for idx in range(ns):
            count, first = struct.unpack_from("<HI", self.data, self.HEADER_SIZE + idx * 6)
            if first + count > np:
                raise BK4Error(f"Invalid subsystem extent at {idx:#x}")
            self.subsystems.append((count, first))

    def _check_data(self, offset: int, size: int) -> None:
        if offset < self.data_offset or size < 0 or offset + size > self.size:
            raise BK4Error("Property points outside bank data")

    def property(self, property_id: int) -> BK4Property:
        if not isinstance(property_id, int) or not 0 <= property_id <= 0xFFFFFFFF:
            raise BK4Error("Invalid property id")
        subsystem, index = property_id >> 16, property_id & 0xFFFF
        if subsystem >= self.num_subsystems:
            raise KeyError(property_id)
        count, first = self.subsystems[subsystem]
        if index >= count:
            raise KeyError(property_id)
        attr, packed = struct.unpack_from(
            "<HI", self.data, self.property_table + (first + index) * 6
        )
        if packed == 0xFFFFFFFF:
            raise KeyError(property_id)
        size, offset = packed >> 24, packed & 0xFFFFFF
        capacity = size
        if size == 0xFF:
            self._check_data(offset, 2)
            size = capacity = struct.unpack_from("<H", self.data, offset)[0]
            offset += 2
        elif size == 0:
            self._check_data(offset, 4)
            size, capacity = struct.unpack_from("<HH", self.data, offset)
            offset += 4
        if size > capacity:
            raise BK4Error("Property size exceeds capacity")
        self._check_data(offset, capacity)
        return BK4Property(
            property_id,
            attr,
            self.offset,
            offset,
            capacity,
            bytes(self.data[offset : offset + size]),
        )


def find_bk4_banks(data: bytes) -> list[BK4Bank]:
    banks = [BK4Bank(data, 0)]
    cursor = banks[0].size
    while True:
        magic = data.find(b"BK4\0", cursor)
        if magic < 0:
            break
        offset = magic - 12
        if offset < cursor:
            cursor = magic + 4
            continue
        try:
            bank = BK4Bank(data, offset)
        except BK4Error:
            cursor = magic + 4
            continue
        banks.append(bank)
        cursor = offset + bank.size
    return banks


# ---- Self-contained Read-Only FAT12 Reader ----


class Fat12Image:
    MAX_DIR_DEPTH = 32

    def __init__(self, data: bytes | memoryview) -> None:
        mv = memoryview(data)
        require(len(mv) >= 512, "FAT12 image truncated")
        self.data = mv
        self.sector = struct.unpack_from("<H", mv, 11)[0]
        require(self.sector in (512, 1024, 2048, 4096), "Invalid FAT12 sector size")
        self.cluster_bytes = self.sector * mv[13]
        require(self.cluster_bytes > 0, "Invalid FAT12 cluster size")
        reserved = struct.unpack_from("<H", mv, 14)[0]
        copies = mv[16]
        roots = struct.unpack_from("<H", mv, 17)[0]
        spf = struct.unpack_from("<H", mv, 22)[0]
        require(reserved >= 1 and copies >= 1 and spf >= 1, "Invalid FAT12 BPB geometry")
        require(bytes(mv[54:62]) == b"FAT12   ", "Expected FAT12 filesystem signature")
        self.fat_start = reserved * self.sector
        self.root_start = self.fat_start + copies * spf * self.sector
        self.root_size = ((roots * 32 + self.sector - 1) // self.sector) * self.sector
        self.data_start = self.root_start + self.root_size
        require(
            self.fat_start < self.root_start <= self.data_start <= len(mv),
            "FAT12 region bounds outside image",
        )
        self.entries: dict[str, dict[str, Any]] = {}
        self._visited_dirs: set[int] = set()
        self._walk([(self.root_start, self.root_size)], "", 0)

    def _chain(self, cluster: int) -> list[tuple[int, int]]:
        seen: set[int] = set()
        result: list[tuple[int, int]] = []
        while 2 <= cluster < 0xFF8:
            require(cluster not in seen, "FAT12 cluster chain loop")
            seen.add(cluster)
            offset = self.data_start + (cluster - 2) * self.cluster_bytes
            require(offset + self.cluster_bytes <= len(self.data), "FAT12 cluster outside image")
            result.append((offset, self.cluster_bytes))
            pos = self.fat_start + cluster * 3 // 2
            require(pos + 2 <= self.root_start and pos + 2 <= len(self.data), "FAT12 FAT entry out of bounds")
            pair = struct.unpack_from("<H", self.data, pos)[0]
            cluster = (pair >> 4) if (cluster & 1) else (pair & 0xFFF)
        require(cluster >= 0xFF8 or not result, "FAT12 chain ended on bad/free cluster")
        return result

    def _walk(self, extents: list[tuple[int, int]], parent: str, depth: int) -> None:
        require(depth <= self.MAX_DIR_DEPTH, "FAT12 directory nesting too deep")
        name_parts: dict[int, bytes] = {}
        for start, size in extents:
            for off in range(start, start + size, 32):
                e = bytes(self.data[off : off + 32])
                if len(e) < 32 or e[0] == 0:
                    return
                if e[0] == 0xE5:
                    name_parts = {}
                    continue
                if e[11] == 0x0F:
                    seq = e[0] & 0x1F
                    if e[0] & 0x40:
                        name_parts = {}
                    name_parts[seq] = e[1:11] + e[14:26] + e[28:32]
                    continue
                if e[11] & 8:
                    name_parts = {}
                    continue
                if name_parts:
                    name = (
                        b"".join(name_parts[i] for i in sorted(name_parts))
                        .decode("utf-16le", errors="replace")
                        .split("\x00", 1)[0]
                        .rstrip("\uffff")
                    )
                else:
                    name = e[:8].decode("ascii", errors="replace").rstrip()
                    ext = e[8:11].decode("ascii", errors="replace").rstrip()
                    if ext:
                        name += "." + ext
                name_parts = {}
                if name in (".", ".."):
                    continue
                path = parent + "/" + name
                cluster = struct.unpack_from("<H", e, 26)[0]
                length = struct.unpack_from("<I", e, 28)[0]
                entry = {
                    "path": path,
                    "size": length,
                    "directory_entry_offset": off,
                    "directory_entry_sha256": sha256_bytes(e),
                    "extents": self._chain(cluster),
                    "is_directory": bool(e[11] & 16),
                }
                key = path.casefold()
                require(key not in self.entries, f"Duplicate FAT12 path: {path}")
                self.entries[key] = entry
                if entry["is_directory"]:
                    require(cluster not in self._visited_dirs, f"FAT12 directory cycle at cluster {cluster}")
                    self._visited_dirs.add(cluster)
                    self._walk(entry["extents"], path, depth + 1)

    def read(self, path: str) -> bytes:
        key = path.casefold()
        require(key in self.entries, f"Missing FAT12 file: {path}")
        e = self.entries[key]
        require(not e["is_directory"], f"Cannot read directory: {path}")
        raw = bytearray()
        want = e["size"]
        for o, n in e["extents"]:
            if len(raw) >= want:
                break
            take = min(n, want - len(raw))
            raw.extend(self.data[o : o + take])
        require(len(raw) >= want, f"FAT12 allocation too short for {path}")
        return bytes(raw)


# ---- Offline Inspection ----


def inspect_logical_image(image_bytes: bytes | memoryview) -> dict[str, Any]:
    """Parse FAT12 + BK4 banks and report all 6 FL2/FL3 slot values."""
    mv = memoryview(image_bytes)
    h256 = hashlib.sha256()
    pos = 0
    while pos < len(mv):
        nxt = min(pos + 65536, len(mv))
        h256.update(mv[pos:nxt])
        pos = nxt
    fs = Fat12Image(mv)
    report: dict[str, Any] = {
        "image_bytes": len(mv),
        "partition_sha256": h256.hexdigest(),
        "fat12_entry_count": len(fs.entries),
        "backups": {},
        "updater": {},
    }

    for name in BACKUP_FILES:
        if name.casefold() not in fs.entries:
            report["backups"][name] = {"present": False}
            continue
        raw = fs.read(name)
        item: dict[str, Any] = {
            "present": True,
            "bytes": len(raw),
            "sha256": sha256_bytes(raw),
            "banks": [],
            "slots": {},
        }
        for offset in EXPECTED_BK4_OFFSETS:
            if offset >= len(raw):
                continue
            try:
                bank = BK4Bank(raw, offset)
                item["banks"].append(
                    {
                        "offset": f"0x{offset:x}",
                        "valid": True,
                        "checksum": f"0x{bank.checksum:08x}",
                        "bytes": bank.size,
                        "subsystems": bank.num_subsystems,
                        "properties": bank.num_properties,
                    }
                )
                if offset == 0:
                    for prop_id, meta in FL_SLOTS.items():
                        prop = bank.property(prop_id)
                        val_hex = prop.data.hex()
                        target_hex = f"{meta['target']:02x}"
                        item["slots"][f"{prop_id:08x}"] = {
                            "look": meta["look"],
                            "value_hex": val_hex,
                            "target_hex": target_hex,
                            "matches_target": (val_hex == target_hex),
                            "attrs": f"0x{prop.attributes:02x}",
                            "bytes": len(prop.data),
                            "file_offset": prop.file_offset,
                        }
            except (BK4Error, KeyError) as exc:
                item["banks"].append(
                    {"offset": f"0x{offset:x}", "valid": False, "error": repr(exc)}
                )
        report["backups"][name] = item

    for path, entry in sorted(fs.entries.items()):
        if path.startswith("/updater/") and not entry["is_directory"]:
            data = fs.read(path)
            report["updater"][path] = {
                "bytes": len(data),
                "sha256": sha256_bytes(data),
                "value_hex": data.hex() if len(data) <= 16 else None,
            }
    return report


def inspect_logical_image_file(img_path: Path) -> dict[str, Any]:
    """Memory-mapped FAT12 + BK4 inspection to keep RSS low on 64 MB Milk-V Duo."""
    require(img_path.stat().st_size >= 512, "FAT12 image truncated")
    with img_path.open("rb") as f:
        with mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as mm:
            return inspect_logical_image(mm)


def allocate_unique_run_dir(base_dir: Path, prefix: str) -> Path:
    """Atomically allocate a collision-free backup directory (safe on RTC-less offline boards)."""
    base_dir.mkdir(parents=True, exist_ok=True)
    seq = 1
    while True:
        cand = base_dir / f"{prefix}_{seq:04d}"
        try:
            cand.mkdir(mode=0o700, exist_ok=False)
            return cand
        except FileExistsError:
            seq += 1


# ---- Fastboot CLI & UART Boot Runners ----


def run_fastboot_cli(
    cli_bin: str,
    run_dir: Path,
    label: str,
    fb_args: list[str],
    *,
    configure_only: bool = False,
    wait_ms: int = 0,
    timeout_ms: int = 5000,
) -> str:
    for a in fb_args:
        require(
            is_fastboot_command_allowed(a, write_slots=False),
            f"Refused non-readonly Fastboot command: {a}",
        )

    cmd = [cli_bin, "--timeout-ms", str(timeout_ms)]
    if wait_ms > 0:
        cmd.extend(["--wait-ms", str(wait_ms)])
    if configure_only:
        cmd.append("--configure-only")
    else:
        cmd.append("--")
        cmd.extend(fb_args)

    log_path = run_dir / f"{label}.log"
    with log_path.open("x", encoding="utf-8") as logf:
        proc = subprocess.run(
            cmd,
            stdout=logf,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=max(60, (wait_ms // 1000) + 60),
        )
    output = log_path.read_text(encoding="utf-8", errors="replace")
    print(output, end="", flush=True)
    require(proc.returncode == 0, f"{label} failed with exit code {proc.returncode}")
    return output


def cmd_backup(args: argparse.Namespace) -> int:
    cfg = load_config(args.config)
    if args.uart_bin:
        cfg["uart_boot_bin"] = args.uart_bin
    if args.uart_dev:
        cfg["uart_device"] = args.uart_dev
    if args.payload:
        cfg["fastboot_payload"] = args.payload
    if args.fastboot_bin:
        cfg["fastboot_cli_bin"] = args.fastboot_bin
    if args.wait_usb_ms is not None:
        cfg["usb_wait_timeout_ms"] = args.wait_usb_ms
    if args.unlock_code is not None:
        cfg["unlock_code"] = args.unlock_code
        cfg = validate_config(cfg)

    cli_bin = cfg["fastboot_cli_bin"]
    require(Path(cli_bin).exists(), f"r5_fastboot_cli not found: {cli_bin}")

    if args.out_dir:
        run_dir = Path(args.out_dir)
        run_dir.mkdir(parents=True, mode=0o700, exist_ok=False)
    else:
        stamp = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
        run_dir = allocate_unique_run_dir(Path(cfg["backup_root"]), f"r5_backup_{stamp}")

    manifest: dict[str, Any] = {
        "schema_version": 1,
        "mode": "readonly_backup",
        "started_utc": utc_now(),
        "run_dir": str(run_dir),
        "usb_reached": False,
        "reboot_acknowledged": False,
        "artifacts": {},
    }
    atomic_write_json(run_dir / "backup_manifest.json", manifest)

    try:
        # 1. UART RAM-boot injection
        if not args.skip_uart_inject:
            uart_bin = cfg["uart_boot_bin"]
            payload_path = Path(cfg["fastboot_payload"])
            require(Path(uart_bin).exists(), f"duo_uart_boot not found: {uart_bin}")
            require(payload_path.is_file(), f"fastboot payload not found: {payload_path}")
            payload_sha = sha256_file(payload_path)
            if cfg["fastboot_payload_sha256"]:
                require(
                    payload_sha == cfg["fastboot_payload_sha256"],
                    f"fastboot payload SHA-256 mismatch: {payload_sha}",
                )
            uart_cmd = [
                uart_bin,
                "inject",
                "--uart",
                cfg["uart_device"],
                "--reset-gpio",
                str(cfg["reset_gpio"]),
                "--multi-en-gpio",
                str(cfg["multi_en_gpio"]),
                "--backend",
                str(cfg["uart_backend"]),
                "--payload",
                str(payload_path),
            ]
            if cfg["fastboot_payload_sha256"]:
                uart_cmd.extend(["--expected-sha256", cfg["fastboot_payload_sha256"]])
            if cfg.get("unlock_code"):
                uart_cmd.extend(["--unlock-code", str(cfg["unlock_code"])])
            uart_log = run_dir / "uart_inject.log"
            with uart_log.open("x", encoding="utf-8") as lf:
                proc = subprocess.run(
                    uart_cmd, stdout=lf, stderr=subprocess.STDOUT, text=True, timeout=60
                )
            print(uart_log.read_text(encoding="utf-8", errors="replace"), end="", flush=True)
            require(proc.returncode == 0, f"duo_uart_boot inject failed ({proc.returncode})")
            manifest["uart_inject"] = {
                "device": cfg["uart_device"],
                "payload_sha256": payload_sha,
                "status": "ok",
            }
        else:
            manifest["uart_inject"] = {"status": "skipped"}

        # 2. Wait for 18d1:4ee0 and set USB configuration 1
        run_fastboot_cli(
            cli_bin,
            run_dir,
            "usb_configure",
            [],
            configure_only=True,
            wait_ms=cfg["usb_wait_timeout_ms"],
            timeout_ms=cfg["usb_transfer_timeout_ms"],
        )
        manifest["usb_reached"] = True
        atomic_write_json(run_dir / "backup_manifest.json", manifest)

        # 3. Query version, partition geometry, and oem darwin watchdog
        probe_out = run_fastboot_cli(
            cli_bin,
            run_dir,
            "probe",
            ["getvar:version", "getvar:max-download-size", "oem partition"],
            timeout_ms=cfg["usb_transfer_timeout_ms"],
        )
        require(
            bool(re.search(r"INFOnflasha2\s+0000c000\s+0000a000\s+fat", probe_out)),
            "Unexpected nflasha2 partition geometry",
        )
        manifest["partition_geometry_verified"] = True

        wdt_checks: list[dict[str, Any]] = []
        target_samples = max(1, int(cfg["watchdog_samples"]))
        idx = 0
        while idx < target_samples:
            if idx > 0:
                time.sleep(max(1, int(cfg["watchdog_interval_sec"])))
            wout = run_fastboot_cli(
                cli_bin,
                run_dir,
                f"darwin_wdt_{idx}",
                ["getvar:version", "oem darwin"],
                timeout_ms=cfg["usb_transfer_timeout_ms"],
            )
            sample = parse_darwin_watchdog(wout)
            sample["utc"] = utc_now()
            wdt_checks.append(sample)
            if idx == 0 and sample["interpretation"] == "zero_requires_stability_check" and target_samples < 2:
                target_samples = 2
            idx += 1
        manifest["watchdog_checks"] = wdt_checks
        manifest["watchdog_quiescent_stable"] = check_watchdog_stability(wdt_checks)
        require(
            manifest["watchdog_quiescent_stable"],
            "Darwin watchdog is not quiescent/stable across repeated samples",
        )

        # 4. Read-only dumps
        pt_file = run_dir / "sdm2_partition_table.raw.bin"
        brom_file = run_dir / "ap_bootrom.bin"
        xts_key_bin = run_dir / "emmc_xts_key.bin"
        xts_key_hex = run_dir / "emmc_xts_key.hex"
        logical_file = run_dir / "nflasha2.logical.img"
        raw_file = run_dir / "nflasha2.raw.img"

        run_fastboot_cli(
            cli_bin,
            run_dir,
            "dump_all",
            [
                PARTITION_TABLE_DUMP_CMD,
                f"upload:{pt_file}",
                "oem dumpbrom",
                f"upload:{brom_file}",
                "oem dumpkey",
                f"upload:{xts_key_bin}",
                "oem partition dump nflasha2",
                f"upload:{logical_file}",
                NFLASHA2_RAW_DUMP_CMD,
                f"upload:{raw_file}",
            ],
            timeout_ms=cfg["usb_transfer_timeout_ms"],
        )

        key_bytes = xts_key_bin.read_bytes()
        require(len(key_bytes) == 64, f"Unexpected emmc_xts_key.bin size: {len(key_bytes)}")
        key_hex_bytes = f"{key_bytes[:32].hex()}\n{key_bytes[32:].hex()}\n".encode("utf-8")
        key_fd = os.open(xts_key_hex, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        try:
            os.write(key_fd, key_hex_bytes)
            os.fsync(key_fd)
        finally:
            os.close(key_fd)

        sha256_lines: list[str] = []
        sha512_lines: list[str] = []
        for label, fpath in (
            ("sdm2_partition_table", pt_file),
            ("ap_bootrom", brom_file),
            ("emmc_xts_key_bin", xts_key_bin),
            ("emmc_xts_key_hex", xts_key_hex),
            ("nflasha2_logical", logical_file),
            ("nflasha2_raw", raw_file),
        ):
            h256, h512 = dual_hash_file(fpath)
            manifest["artifacts"][label] = {
                "filename": fpath.name,
                "bytes": fpath.stat().st_size,
                "sha256": h256,
                "sha512": h512,
            }
            sha256_lines.append(f"{h256}  {fpath.name}\n")
            sha512_lines.append(f"{h512}  {fpath.name}\n")
        (run_dir / "SHA256SUMS.txt").write_text("".join(sha256_lines), encoding="utf-8")
        (run_dir / "SHA512SUMS.txt").write_text("".join(sha512_lines), encoding="utf-8")
        atomic_write_json(run_dir / "backup_manifest.json", manifest)

        # 5. Low-RSS memory-mapped FAT12+BK4 slot inspection
        manifest["nflasha2_inspection"] = inspect_logical_image_file(logical_file)

        # 6. Normal reboot
        if not args.no_reboot:
            rb_out = run_fastboot_cli(
                cli_bin,
                run_dir,
                "reboot",
                ["reboot"],
                timeout_ms=cfg["usb_transfer_timeout_ms"],
            )
            require("COMMAND reboot\nREPLY OKAY" in rb_out, "Missing reboot OKAY acknowledgment")
            manifest["reboot_acknowledged"] = True

        manifest["state"] = "completed"
        manifest["finished_utc"] = utc_now()
        atomic_write_json(run_dir / "backup_manifest.json", manifest)
        print(f"Backup complete: {run_dir / 'backup_manifest.json'}")
        return 0

    except Exception as exc:
        manifest["state"] = "failed"
        manifest["error"] = repr(exc)
        if manifest.get("usb_reached") and not manifest.get("reboot_acknowledged") and not args.no_reboot:
            try:
                rb_out = run_fastboot_cli(
                    cli_bin,
                    run_dir,
                    "cleanup_reboot",
                    ["reboot"],
                    timeout_ms=cfg["usb_transfer_timeout_ms"],
                )
                if "COMMAND reboot\nREPLY OKAY" in rb_out:
                    manifest["reboot_acknowledged"] = True
            except Exception as cleanup_exc:
                manifest["cleanup_reboot_error"] = repr(cleanup_exc)
        manifest["finished_utc"] = utc_now()
        atomic_write_json(run_dir / "backup_manifest.json", manifest)
        raise


def cmd_inspect(args: argparse.Namespace) -> int:
    img_path = Path(args.image)
    require(img_path.is_file(), f"Image not found: {img_path}")
    report = inspect_logical_image_file(img_path)

    if args.json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
        return 0

    print(f"Image: {img_path} ({report['image_bytes']} bytes)")
    print(f"SHA256: {report['partition_sha256']}")
    print(f"FAT12 entries: {report['fat12_entry_count']}")
    for name in BACKUP_FILES:
        binfo = report["backups"].get(name, {})
        if not binfo.get("present"):
            print(f"\n[{name}] MISSING")
            continue
        print(f"\n[{name}] {binfo['bytes']} bytes  sha256={binfo['sha256'][:16]}...")
        for bank in binfo["banks"]:
            if bank["valid"]:
                print(
                    f"  BK4@{bank['offset']}: OK size={bank['bytes']} "
                    f"checksum={bank['checksum']} props={bank['properties']}"
                )
            else:
                print(f"  BK4@{bank['offset']}: INVALID ({bank['error']})")
        print("  FL2/FL3 Slots:")
        for pid, sinfo in binfo["slots"].items():
            mark = "TARGET" if sinfo["matches_target"] else "stock/other"
            print(
                f"    {pid} ({sinfo['look']}): 0x{sinfo['value_hex']} "
                f"(target=0x{sinfo['target_hex']}, {mark}) @ offset {sinfo['file_offset']}"
            )
    return 0


# ---- Synthetic FAT12 + BK4 Builder for Offline Self-Check ----


def _build_synthetic_bk4(slot_values: dict[int, int]) -> bytes:
    """Create a valid minimal BK4 bank containing the 6 FL2/FL3 properties."""
    # Subsystem 0x02cf, indices up to 0x0b99 -> allocate exact minimal subsystem table
    num_subsystems = 0x02D0
    # Only subsystem 0x02cf has properties (indices 0..0x0b9a)
    max_idx = max(k & 0xFFFF for k in slot_values) + 1
    num_properties = max_idx

    header_size = 0x100
    sub_table_size = num_subsystems * 6
    prop_table_size = num_properties * 6
    data_offset = header_size + sub_table_size + prop_table_size

    payload = bytearray()
    prop_entries = [struct.pack("<HI", 0, 0xFFFFFFFF)] * num_properties
    for prop_id, val in sorted(slot_values.items()):
        idx = prop_id & 0xFFFF
        rel_off = data_offset + len(payload)
        payload.append(val & 0xFF)
        packed = (1 << 24) | rel_off  # size=1, offset=rel_off
        prop_entries[idx] = struct.pack("<HI", 0x60, packed)

    buf = bytearray(data_offset + len(payload))
    buf[12:16] = b"BK4\0"
    struct.pack_into(
        "<5I", buf, 0x10, num_subsystems, num_properties, data_offset, len(payload), 0
    )
    # Populate subsystem 0x02cf entry
    struct.pack_into("<HI", buf, header_size + 0x02CF * 6, num_properties, 0)
    prop_table_off = header_size + sub_table_size
    for i, entry in enumerate(prop_entries):
        buf[prop_table_off + i * 6 : prop_table_off + (i + 1) * 6] = entry
    buf[data_offset:] = payload

    checksum = sum(buf[:0x20]) + sum(buf[0x24:])
    struct.pack_into("<I", buf, 0x20, checksum)
    return bytes(buf)


def _build_synthetic_fat12(files: dict[str, bytes]) -> bytes:
    """Create a valid minimal FAT12 image containing the given root files."""
    sector = 512
    spc = 1
    reserved = 1
    fat_copies = 2
    root_entries = 16
    spf = 4
    root_sectors = (root_entries * 32 + sector - 1) // sector
    data_start_sec = reserved + fat_copies * spf + root_sectors

    # Calculate needed clusters
    next_cluster = 2
    file_layouts: list[tuple[str, bytes, int, list[int]]] = []
    for name, content in files.items():
        n_clusters = max(1, (len(content) + sector - 1) // sector)
        clusters = list(range(next_cluster, next_cluster + n_clusters))
        next_cluster += n_clusters
        file_layouts.append((name, content, clusters[0], clusters))

    total_sectors = data_start_sec + next_cluster + 4
    img = bytearray(total_sectors * sector)

    # Boot sector BPB
    struct.pack_into("<H", img, 11, sector)
    img[13] = spc
    struct.pack_into("<H", img, 14, reserved)
    img[16] = fat_copies
    struct.pack_into("<H", img, 17, root_entries)
    struct.pack_into("<H", img, 22, spf)
    img[54:62] = b"FAT12   "

    def set_fat12(fat_base: int, cl: int, val: int) -> None:
        pos = fat_base + (cl * 3) // 2
        cur = struct.unpack_from("<H", img, pos)[0]
        if cl & 1:
            cur = (cur & 0x000F) | ((val & 0xFFF) << 4)
        else:
            cur = (cur & 0xF000) | (val & 0xFFF)
        struct.pack_into("<H", img, pos, cur)

    fat_base = reserved * sector
    set_fat12(fat_base, 0, 0xFF8)
    set_fat12(fat_base, 1, 0xFFF)

    root_base = (reserved + fat_copies * spf) * sector
    data_base = data_start_sec * sector

    for idx, (name, content, first_cl, clusters) in enumerate(file_layouts):
        stem, dot, ext = name.upper().partition(".")
        entry = bytearray(32)
        entry[0:8] = stem.ljust(8)[:8].encode("ascii")
        entry[8:11] = ext.ljust(3)[:3].encode("ascii")
        entry[11] = 0x20
        struct.pack_into("<H", entry, 26, first_cl)
        struct.pack_into("<I", entry, 28, len(content))
        img[root_base + idx * 32 : root_base + (idx + 1) * 32] = entry

        for i, cl in enumerate(clusters):
            nxt = clusters[i + 1] if i + 1 < len(clusters) else 0xFFF
            set_fat12(fat_base, cl, nxt)
            chunk = content[i * sector : (i + 1) * sector]
            off = data_base + (cl - 2) * sector
            img[off : off + len(chunk)] = chunk

    # Mirror FAT1 to FAT2
    fat_bytes = spf * sector
    img[fat_base + fat_bytes : fat_base + 2 * fat_bytes] = img[fat_base : fat_base + fat_bytes]
    return bytes(img)


def cmd_selfcheck(_args: argparse.Namespace) -> int:
    checks: list[str] = []

    # 1. Command allowlist checks
    require(is_fastboot_command_allowed("getvar:version"), "readonly getvar failed")
    require(is_fastboot_command_allowed("oem darwin"), "readonly oem darwin failed")
    require(is_fastboot_command_allowed("oem dumpkey"), "readonly oem dumpkey failed")
    require(is_fastboot_command_allowed("oem partition dump nflasha2"), "readonly dump failed")
    require(is_fastboot_command_allowed("upload:/tmp/a.bin"), "readonly upload failed")
    require(is_fastboot_command_allowed("reboot"), "readonly reboot failed")
    require(not is_fastboot_command_allowed("flash:nflasha2"), "readonly MUST reject flash:")
    require(not is_fastboot_command_allowed("download:/tmp/p.img"), "readonly MUST reject download:")
    require(is_fastboot_command_allowed("flash:nflasha2", write_slots=True), "write_slots flash failed")
    require(not is_fastboot_command_allowed("flash:nflasha6", write_slots=True), "write_slots MUST reject nflasha6")
    require(not is_fastboot_command_allowed("reboot\nflash:nflasha2"), "control char injection must fail")
    checks.append("PASS allowlist_readonly_and_write_slots")

    # 2. Watchdog parser checks
    w_dis = parse_darwin_watchdog(
        "REPLY INFOcounters @200026fc: ff ff ff ff\nREPLY INFOreloads  @2000003c: 00 0a 00\nREPLY OKAY\n"
    )
    require(w_dis["interpretation"] == "disabled" and check_watchdog_stability([w_dis]), "disabled WDT failed")

    w_zero = parse_darwin_watchdog(
        "REPLY INFOcounters @200026fc: 00 00 00 00\nREPLY INFOreloads  @2000003c: 0a 00 0a\nREPLY OKAY\n"
    )
    require(w_zero["interpretation"] == "zero_requires_stability_check", "zero WDT failed")
    require(not check_watchdog_stability([w_zero]), "single zero sample must not be stable")
    require(check_watchdog_stability([w_zero, dict(w_zero), dict(w_zero)]), "triple zero sample must be stable")

    for bad in (
        "REPLY INFOcounters @200026fc: 00 01 00 00\nREPLY INFOreloads  @2000003c: 00 00 00\n",
        "REPLY INFOcounters @200026fc: ff ff ff ff\nREPLY INFOreloads  @2000003c: 00 05 00\n",
        "REPLY OKAY\n",
    ):
        failed = False
        try:
            parse_darwin_watchdog(bad)
        except WorkflowError:
            failed = True
        require(failed, f"Unsafe WDT output was not rejected: {bad!r}")
    checks.append("PASS darwin_watchdog_parser")

    # 3. Config validation checks
    example_cfg_path = Path(__file__).resolve().parent / "config.example.json"
    require(example_cfg_path.is_file(), "config.example.json missing")
    loaded = validate_config(json.loads(example_cfg_path.read_text(encoding="utf-8")))
    require(loaded["reset_gpio"] == 375, "Unexpected default reset_gpio")
    require(loaded["uart_backend"] == "linux", "Unexpected default uart_backend")

    bad_cfg_rejected = False
    try:
        validate_config({"fastboot_payload_sha256": "NOT_HEX"})
    except WorkflowError:
        bad_cfg_rejected = True
    require(bad_cfg_rejected, "Invalid config sha256 was not rejected")
    checks.append("PASS config_validation")

    # 4. Synthetic FAT12 + BK4 round-trip inspection of all 6 FL2/FL3 slots
    sample_slots = {
        0x02CF0B69: 0x0A,
        0x02CF0B6F: 0x0B,
        0x02CF0B93: 0x00,
        0x02CF0B95: 0x0B,
        0x02CF0B97: 0x0A,
        0x02CF0B99: 0x00,
    }
    bk4 = _build_synthetic_bk4(sample_slots)
    fat = _build_synthetic_fat12({"BACKUP.BIN": bk4, "BACKUP.BAK": bk4})
    insp = inspect_logical_image(fat)
    for bname in BACKUP_FILES:
        slots = insp["backups"][bname]["slots"]
        require(len(slots) == 6, f"Expected 6 FL2/FL3 slots in {bname}")
        for pid, expected_val in sample_slots.items():
            got = slots[f"{pid:08x}"]["value_hex"]
            require(got == f"{expected_val:02x}", f"Slot {pid:08x} mismatch: {got}")
    checks.append("PASS fat12_bk4_six_slot_inspector")

    for line in checks:
        print(line)
    print("SELFCHECK OK")
    return 0


def load_config(path: str | None) -> dict[str, Any]:
    if not path:
        return validate_config({})
    raw = json.loads(Path(path).read_text(encoding="utf-8"))
    return validate_config(raw)


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Milk-V Duo Sony A7R V Fastboot Workflow Orchestrator (default safe mode: read-only backup)"
    )
    sub = parser.add_subparsers(dest="subcommand", required=True)

    p_bak = sub.add_parser("backup", help="Safe read-only acquisition, manifest generation, and reboot")
    p_bak.add_argument("--config", help="Path to JSON config (see config.example.json)")
    p_bak.add_argument("--out-dir", help="Explicit output directory for this backup run")
    p_bak.add_argument("--uart-bin", help="Override duo_uart_boot binary path")
    p_bak.add_argument("--uart-dev", help="Override UART device path (e.g. /dev/ttyS1)")
    p_bak.add_argument("--payload", help="Override fastboot.bin payload path")
    p_bak.add_argument("--fastboot-bin", help="Override r5_fastboot_cli binary path")
    p_bak.add_argument("--wait-usb-ms", type=int, help="Override USB enumeration wait timeout (ms)")
    p_bak.add_argument("--unlock-code", help="Optional 32-bit BootROM unlock code (e.g. 0x12345678)")
    p_bak.add_argument("--skip-uart-inject", action="store_true", help="Skip UART boot (camera already in RAM fastboot)")
    p_bak.add_argument("--no-reboot", action="store_true", help="Do not send reboot after backup")
    p_bak.set_defaults(func=cmd_backup)

    p_ins = sub.add_parser("inspect", help="Offline FAT12 + BK4 + FL2/FL3 slot inspection of nflasha2.logical.img")
    p_ins.add_argument("image", help="Path to nflasha2.logical.img")
    p_ins.add_argument("--json", action="store_true", help="Emit JSON output")
    p_ins.set_defaults(func=cmd_inspect)

    p_chk = sub.add_parser("selfcheck", help="Offline self-test of allowlist, watchdog parser, config, and BK4/FAT12")
    p_chk.set_defaults(func=cmd_selfcheck)

    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except WorkflowError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
