#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Clean-room ARM64 B/BL BCJ + LZMA1 (lc=0, lp=2, pb=2) packer & verifier."""

import lzma
import struct
import sys

LZMA1_FILTER = {
    "id": lzma.FILTER_LZMA1,
    "lc": 0,
    "lp": 2,
    "pb": 2,
    "dict_size": 16384,
}


def arm64_bcj(data: bytes, encode: bool) -> bytes:
    out = bytearray(data)
    sign = 1 if encode else -1
    for off in range(0, len(out) - 3, 4):
        w = struct.unpack_from("<I", out, off)[0]
        if ((w >> 26) & 0x1F) == 0x05:  # AArch64 B (0x05) & BL (0x25)
            imm = (w + sign * (off >> 2)) & 0x03FFFFFF
            struct.pack_into("<I", out, off, (w & 0xFC000000) | imm)
    return bytes(out)


def lzma1_compress(data: bytes) -> bytes:
    filtered = arm64_bcj(data, encode=True)
    best = None
    cands = [
        {},
        {"preset": 6},
        {"preset": 9},
        {"preset": 9 | lzma.PRESET_EXTREME},
    ]
    for mf in (lzma.MF_BT2, lzma.MF_BT4, lzma.MF_HC4):
        for nl in (8, 10, 12, 14, 16, 18, 20, 24, 28, 32, 40, 48, 64, 96, 128, 192, 273):
            cands.append({"mf": mf, "mode": lzma.MODE_NORMAL, "nice_len": nl, "depth": 512})
    for opts in cands:
        flt = dict(LZMA1_FILTER)
        flt.update(opts)
        comp = lzma.compress(filtered, format=lzma.FORMAT_RAW, filters=[flt])
        if best is None or len(comp) < len(best):
            best = comp
    return struct.pack("<I", len(data)) + best


def lzma1_decompress(blob: bytes) -> bytes:
    (raw_len,) = struct.unpack_from("<I", blob, 0)
    out = lzma.decompress(blob[4:], format=lzma.FORMAT_RAW, filters=[LZMA1_FILTER])
    assert len(out) == raw_len, f"length mismatch {len(out)} != {raw_len}"
    return arm64_bcj(out, encode=False)


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write(f"usage: {sys.argv[0]} <in.bin> <out.lzma>\n")
        return 2
    raw = open(sys.argv[1], "rb").read()
    packed = lzma1_compress(raw)
    if lzma1_decompress(packed) != raw:
        sys.stderr.write("ERROR: LZMA1 Python round-trip verification failed!\n")
        return 1
    open(sys.argv[2], "wb").write(packed)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
