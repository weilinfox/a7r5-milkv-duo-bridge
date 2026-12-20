#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Clean-room LZSS packer + bit-exact round-trip verifier for opengate/sfx_stub.S."""

import struct
import sys


def lzss_compress(data: bytes) -> bytes:
    out = bytearray()
    out += struct.pack("<I", len(data))
    i = 0
    n = len(data)
    while i < n:
        flag_pos = len(out)
        out.append(0)
        flags = 0
        for bit in range(8):
            if i >= n:
                break
            best_len = 0
            best_off = 0
            start = max(0, i - 4096)
            max_l = min(18, n - i)
            if max_l >= 3:
                key = data[i : i + 3]
                pos = data.find(key, start, i)
                while pos != -1:
                    l = 3
                    while l < max_l and data[pos + l] == data[i + l]:
                        l += 1
                    if l > best_len:
                        best_len = l
                        best_off = i - pos
                        if l == max_l:
                            break
                    pos = data.find(key, pos + 1, i)
            if best_len >= 3:
                flags |= 1 << bit
                tok = ((best_off - 1) << 4) | (best_len - 3)
                out.append(tok & 0xFF)
                out.append((tok >> 8) & 0xFF)
                i += best_len
            else:
                out.append(data[i])
                i += 1
        out[flag_pos] = flags
    return bytes(out)


def lzss_decompress(blob: bytes) -> bytes:
    raw_len = struct.unpack_from("<I", blob, 0)[0]
    src = 4
    dst = bytearray()
    while len(dst) < raw_len:
        flags = blob[src]
        src += 1
        for _ in range(8):
            if len(dst) >= raw_len:
                break
            if flags & 1:
                tok = blob[src] | (blob[src + 1] << 8)
                src += 2
                length = (tok & 0xF) + 3
                off = (tok >> 4) + 1
                assert off <= len(dst), f"invalid LZSS back-ref off={off} > dst={len(dst)}"
                for _ in range(length):
                    dst.append(dst[-off])
            else:
                dst.append(blob[src])
                src += 1
            flags >>= 1
    assert len(dst) == raw_len, f"LZSS length overshoot: {len(dst)} != {raw_len}"
    return bytes(dst)


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write(f"usage: {sys.argv[0]} <in.bin> <out.lzss>\n")
        return 2
    raw = open(sys.argv[1], "rb").read()
    packed = lzss_compress(raw)
    check = lzss_decompress(packed)
    if check != raw:
        sys.stderr.write("ERROR: LZSS round-trip verification failed!\n")
        return 1
    open(sys.argv[2], "wb").write(packed)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
