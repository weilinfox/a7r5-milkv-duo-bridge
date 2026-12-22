/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Clean-room bare-metal ARM64 B/BL BCJ + LZMA1 (lc=0, lp=2, pb=2, dict=16384)
 * decoder for CXD90057 (Mira) eSRAM SFX wrapper.
 */

#include <stdint.h>

#ifdef R5_LZMA_HOST_TEST
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define SFX_NOINLINE
#else
#define SFX_NOINLINE __attribute__((noinline))
#endif

#define LZMA_PROB_INIT      1024u
#define LZMA_STATE_ADDR     0xFE100000ull
#define LZMA_PB_MASK        3u
#define LZMA_NUM_PROBS      4246u

#define OFF_IS_MATCH        0
#define OFF_IS_REP          48
#define OFF_IS_REP_G0       60
#define OFF_IS_REP_G1       72
#define OFF_IS_REP_G2       84
#define OFF_IS_REP0_LONG    96
#define OFF_POS_SLOT        144
#define OFF_SPEC_POS        (OFF_POS_SLOT + 256)
#define OFF_ALIGN           (OFF_SPEC_POS + 114)
#define OFF_LEN_CODER       (OFF_ALIGN + 16)
#define OFF_REP_LEN_CODER   (OFF_LEN_CODER + 322)
#define OFF_LITERAL         (OFF_REP_LEN_CODER + 322)

struct lzma_state {
    const uint8_t *src;
    uint32_t range;
    uint32_t code;
    uint32_t rep[4];
    uint16_t probs[LZMA_NUM_PROBS];
#ifdef R5_LZMA_HOST_TEST
    const uint8_t *src_end;
#endif
};

#ifdef R5_LZMA_HOST_TEST
static struct lzma_state *g_st;
#define ST g_st
#else
#define ST ((struct lzma_state *)(uintptr_t)LZMA_STATE_ADDR)
#endif

static SFX_NOINLINE uint32_t rc_bit(int32_t idx)
{
    struct lzma_state *s = ST;
    uint32_t bit = 0u, range = s->range, code = s->code;
    if (idx < 0) {
        range >>= 1;
        if (code >= range) {
            code -= range;
            bit = 1u;
        }
    } else {
        uint16_t *p = &s->probs[idx];
        uint32_t prob = *p;
        uint32_t bound = (range >> 11) * prob;
        if (code < bound) {
            range = bound;
            *p = (uint16_t)(prob + ((2048u - prob) >> 5));
        } else {
            range -= bound;
            code -= bound;
            *p = (uint16_t)(prob - (prob >> 5));
            bit = 1u;
        }
    }
    if (range < (1u << 24)) {
        range <<= 8;
        code = (code << 8) |
#ifdef R5_LZMA_HOST_TEST
               (s->src < s->src_end ? *s->src++ : 0u);
#else
               *s->src++;
#endif
    }
    s->range = range;
    s->code = code;
    return bit;
}

static SFX_NOINLINE uint32_t decode_bits(int32_t base, int32_t sbits)
{
    uint32_t lim = 1u << ((sbits < 0) ? -sbits : sbits);
    uint32_t m = 1u, rev = 0u;
    do {
        uint32_t bit = rc_bit((base < 0) ? -1 : (base + (int32_t)m));
        m = (m << 1) | bit;
        rev = (rev >> 1) | (bit << 15);
    } while (m < lim);
    return (sbits < 0) ? (rev >> (16 + sbits)) : (m - lim);
}

static SFX_NOINLINE uint32_t decode_len(int32_t base, uint32_t ps)
{
    int32_t p8 = (int32_t)(ps << 3);
    if (!rc_bit(base)) {
        return decode_bits(base + 2 + p8, 3);
    }
    if (!rc_bit(base + 1)) {
        return 8u + decode_bits(base + 34 + p8, 3);
    }
    return 16u + decode_bits(base + 66, 8);
}

uint8_t *r5_sfx_lzma_unpack(const uint8_t *hdr, uint8_t *dst)
{
    struct lzma_state *s = ST;
#ifdef R5_LZMA_HOST_TEST
    uint8_t *base_dst = dst;
    uint32_t raw_len = (uint32_t)hdr[0] | ((uint32_t)hdr[1] << 8) |
                       ((uint32_t)hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
#else
    uint32_t raw_len = ((const uint32_t *)hdr)[0];
#endif
    uint8_t *end = dst + raw_len;
    const uint8_t *src = hdr + 5;

    for (uint32_t i = 0u; i < LZMA_NUM_PROBS; i++) {
        s->probs[i] = LZMA_PROB_INIT;
    }
    uint32_t c = 0u;
    for (uint32_t i = 0u; i < 4u; i++) {
        c = (c << 8) | *src++;
        s->rep[i] = 1u;
    }
    s->range = 0xFFFFFFFFu;
    s->code = c;
    s->src = src;

    uint32_t state = 0u;
    while (dst < end) {
#ifdef R5_LZMA_HOST_TEST
        uint32_t ps = (uint32_t)(dst - base_dst) & LZMA_PB_MASK;
#else
        uint32_t ps = (uint32_t)(uintptr_t)dst & LZMA_PB_MASK;
#endif
        int32_t st_pb = (int32_t)((state << 2) + ps);
        if (!rc_bit(st_pb)) {
            uint32_t sym = 1u;
            uint32_t lit_base = (uint32_t)OFF_LITERAL + (ps * 0x300u);
            uint32_t mb = (state >= 7u) ? ((uint32_t)*(dst - s->rep[0]) | 0x100u) : 0u;
            while (sym < 0x100u) {
                uint32_t idx = lit_base + sym;
                uint32_t mbit = (mb >> 7) & 1u;
                if (mb) {
                    mb = (mb << 1) | 0x100u;
                    idx += (1u + mbit) << 8;
                }
                uint32_t bit = rc_bit((int32_t)idx);
                sym = (sym << 1) | bit;
                if (mbit != bit) {
                    mb = 0u;
                }
            }
            *dst++ = (uint8_t)sym;
            state = (state < 4u) ? 0u : (state - ((state < 10u) ? 3u : 6u));
        } else {
            uint32_t len = 1u;
            if (rc_bit(OFF_IS_REP + (int32_t)state)) {
                if (!rc_bit(OFF_IS_REP_G0 + (int32_t)state)) {
                    if (!rc_bit(OFF_IS_REP0_LONG + st_pb)) {
                        state = (state < 7u) ? 9u : 11u;
                        goto copy;
                    }
                } else {
                    uint32_t d = s->rep[1];
                    if (rc_bit(OFF_IS_REP_G1 + (int32_t)state)) {
                        if (!rc_bit(OFF_IS_REP_G2 + (int32_t)state)) {
                            d = s->rep[2];
                        } else {
                            d = s->rep[3];
                            s->rep[3] = s->rep[2];
                        }
                        s->rep[2] = s->rep[1];
                    }
                    s->rep[1] = s->rep[0];
                    s->rep[0] = d;
                }
                len = 2u + decode_len(OFF_REP_LEN_CODER, ps);
                state = (state < 7u) ? 8u : 11u;
            } else {
                s->rep[3] = s->rep[2];
                s->rep[2] = s->rep[1];
                s->rep[1] = s->rep[0];
                len = 2u + decode_len(OFF_LEN_CODER, ps);
                state = (state < 7u) ? 7u : 10u;

                uint32_t lps = (len - 2u < 4u) ? (len - 2u) : 3u;
                uint32_t ps_slot = decode_bits(OFF_POS_SLOT + (int32_t)(lps << 6), 6);
                uint32_t d = ps_slot;
                if (ps_slot >= 4u) {
                    uint32_t dbits = (ps_slot >> 1) - 1u;
                    d = (2u | (ps_slot & 1u)) << dbits;
                    if (ps_slot < 14u) {
                        d += decode_bits(OFF_SPEC_POS + (int32_t)(d - ps_slot) - 1, -(int32_t)dbits);
                    } else {
                        d += decode_bits(-1, (int32_t)(dbits - 4u)) << 4;
                        d += decode_bits(OFF_ALIGN, -4);
                    }
                }
                if (d == 0xFFFFFFFFu) {
                    break;
                }
                s->rep[0] = d + 1u;
            }
        copy:
            do {
                *dst = *(dst - s->rep[0]);
                dst++;
            } while (--len && dst < end);
        }
    }

#ifdef R5_LZMA_HOST_TEST
    for (uint32_t off = 0u; off + 4u <= raw_len; off += 4u) {
        uint32_t w;
        memcpy(&w, base_dst + off, 4);
        if ((w & 0x7C000000u) == 0x14000000u) {
            uint32_t imm = (w - (off >> 2)) & 0x03FFFFFFu;
            w = (w & 0xFC000000u) | imm;
            memcpy(base_dst + off, &w, 4);
        }
    }
#endif
    return dst;
}

#ifdef R5_LZMA_HOST_TEST
static uint8_t *read_all(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1u);
    if (!buf) { fclose(f); return NULL; }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf); fclose(f); return NULL;
    }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

int main(int argc, char **argv)
{
    if (argc != 3) return 2;
    size_t lz_len = 0, raw_len = 0;
    uint8_t *lz = read_all(argv[1], &lz_len);
    uint8_t *raw = read_all(argv[2], &raw_len);
    if (!lz || !raw || lz_len < 9) return 1;
    uint32_t hdr_raw = (uint32_t)lz[0] | ((uint32_t)lz[1] << 8) |
                       ((uint32_t)lz[2] << 16) | ((uint32_t)lz[3] << 24);
    if (hdr_raw != raw_len) return 1;
    g_st = (struct lzma_state *)calloc(1, sizeof(*g_st));
    if (!g_st) return 1;
    g_st->src_end = lz + lz_len;
    uint8_t *out = (uint8_t *)calloc(1, raw_len + 16u);
    if (!out) return 1;
    uint8_t *end = r5_sfx_lzma_unpack(lz, out);
    if ((size_t)(end - out) != raw_len || memcmp(out, raw, raw_len) != 0) {
        fprintf(stderr, "ERROR: sfx_lzma_host mismatch!\n");
        return 1;
    }
    free(g_st); free(out); free(lz); free(raw);
    return 0;
}
#endif
