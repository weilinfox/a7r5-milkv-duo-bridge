#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Clean-room LZMA1 packer + round-trip verifier for opengate/sfx_lzma.c."""

import lzma
import struct
import sys

LZMA1_FILTER = {
    "id": lzma.FILTER_LZMA1,
    "lc": 0,
    "lp": 0,
    "pb": 0,
    "dict_size": 16384,
}


def lzma1_compress(data: bytes) -> bytes:
    best = None
    cands = [
        {},
        {"preset": 6},
        {"preset": 9},
        {"preset": 9 | lzma.PRESET_EXTREME},
    ]
    for mf in (lzma.MF_BT2, lzma.MF_BT4, lzma.MF_HC4):
        for nl in (14, 16, 18, 20, 24, 32, 64, 128):
            cands.append({"mf": mf, "mode": lzma.MODE_NORMAL, "nice_len": nl})
    for opts in cands:
        flt = dict(LZMA1_FILTER)
        flt.update(opts)
        comp = lzma.compress(data, format=lzma.FORMAT_RAW, filters=[flt])
        if best is None or len(comp) < len(best):
            best = comp
    return struct.pack("<II", len(data), len(best)) + best


def lzma1_decompress(blob: bytes) -> bytes:
    raw_len, comp_len = struct.unpack_from("<II", blob, 0)
    stream = blob[8 : 8 + comp_len]
    assert len(stream) == comp_len, f"truncated stream {len(stream)} != {comp_len}"
    out = lzma.decompress(stream, format=lzma.FORMAT_RAW, filters=[LZMA1_FILTER])
    assert len(out) == raw_len, f"length mismatch {len(out)} != {raw_len}"
    return out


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
