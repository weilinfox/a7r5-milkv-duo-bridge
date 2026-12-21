/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Clean-room bare-metal LZMA1 (lc=0, lp=0, pb=0, dict_size=16384) decoder
 * for CXD90057 (Mira) eSRAM SFX wrapper.
 *
 * Compiled with -Oz -mgeneral-regs-only -mstrict-align (0 FP/NEON insns).
 * Uses 2614 x uint16_t = 5228 B probability table in USBDMA (0xFE100000),
 * leaving 0xFE020000..0xFE027FFF (SFX) and 0xFE028000+ (unpacked) disjoint.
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
#define LZMA_NUM_PROBS      2614u                      /* 1846 + 768 */

#define OFF_IS_MATCH        0
#define OFF_IS_REP          12
#define OFF_IS_REP_G0       24
#define OFF_IS_REP_G1       36
#define OFF_IS_REP_G2       48
#define OFF_IS_REP0_LONG    60
#define OFF_POS_SLOT        72                         /* 4 * 64 = 256 */
#define OFF_SPEC_POS        (OFF_POS_SLOT + 256)       /* 114 */
#define OFF_ALIGN           (OFF_SPEC_POS + 114)       /* 16 */
#define OFF_LEN_CODER       (OFF_ALIGN + 16)           /* 274 */
#define OFF_REP_LEN_CODER   (OFF_LEN_CODER + 274)      /* 274 */
#define OFF_LITERAL         (OFF_REP_LEN_CODER + 274)  /* 768 */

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
    uint32_t bits = (sbits < 0) ? (uint32_t)(-sbits) : (uint32_t)sbits;
    uint32_t m = 1u, sym = 0u, i = 0u;
    do {
        uint32_t bit = rc_bit((base < 0) ? -1 : (base + (int32_t)m));
        m = (m << 1) | bit;
        sym |= bit << i++;
    } while (i < bits);
    return (sbits < 0) ? sym : (m - (1u << bits));
}

static SFX_NOINLINE uint32_t decode_len(int32_t base)
{
    if (!rc_bit(base)) {
        return decode_bits(base + 2, 3);
    }
    if (!rc_bit(base + 1)) {
        return 8u + decode_bits(base + 10, 3);
    }
    return 16u + decode_bits(base + 18, 8);
}

uint8_t *r5_sfx_lzma_unpack(const uint8_t *hdr, uint8_t *dst)
{
    struct lzma_state *s = ST;
#ifdef R5_LZMA_HOST_TEST
    uint32_t raw_len = (uint32_t)hdr[0] | ((uint32_t)hdr[1] << 8) |
                       ((uint32_t)hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
    uint32_t comp_len = (uint32_t)hdr[4] | ((uint32_t)hdr[5] << 8) |
                        ((uint32_t)hdr[6] << 16) | ((uint32_t)hdr[7] << 24);
    s->src_end = hdr + 8 + comp_len;
#else
    uint32_t raw_len = ((const uint32_t *)hdr)[0];
#endif
    uint8_t *end = dst + raw_len;
    const uint8_t *src = hdr + 8;

    for (uint32_t i = 0u; i < LZMA_NUM_PROBS; i++) {
        s->probs[i] = LZMA_PROB_INIT;
    }
    s->range = 0xFFFFFFFFu;
    uint32_t c = 0u;
    for (uint32_t i = 1u; i < 5u; i++) {
        c = (c << 8) | src[i];
    }
    s->code = c;
    s->src = src + 5;
    for (uint32_t i = 0u; i < 4u; i++) {
        s->rep[i] = 1u;
    }

    uint32_t state = 0u;
    while (dst < end) {
        if (!rc_bit((int32_t)state)) {
            uint32_t sym = 1u;
            uint32_t mb = (state >= 7u) ? ((uint32_t)*(dst - s->rep[0]) | 0x100u) : 0u;
            while (sym < 0x100u) {
                uint32_t idx = (uint32_t)OFF_LITERAL + sym;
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
                    if (!rc_bit(OFF_IS_REP0_LONG + (int32_t)state)) {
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
                len = 2u + decode_len(OFF_REP_LEN_CODER);
                state = (state < 7u) ? 8u : 11u;
            } else {
                s->rep[3] = s->rep[2];
                s->rep[2] = s->rep[1];
                s->rep[1] = s->rep[0];
                len = 2u + decode_len(OFF_LEN_CODER);
                state = (state < 7u) ? 7u : 10u;

                uint32_t lps = (len - 2u < 4u) ? (len - 2u) : 3u;
                uint32_t ps = decode_bits(OFF_POS_SLOT + (int32_t)(lps << 6), 6);
                uint32_t d = ps;
                if (ps >= 4u) {
                    uint32_t dbits = (ps >> 1) - 1u;
                    d = (2u | (ps & 1u)) << dbits;
                    if (ps < 14u) {
                        d += decode_bits(OFF_SPEC_POS + (int32_t)(d - ps) - 1, -(int32_t)dbits);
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
    return dst;
}

#ifdef R5_LZMA_HOST_TEST
static uint8_t *read_all(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) {
        fclose(f);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1u);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s <packed.lzma> <expected_raw.bin>\n", argv[0]);
        return 2;
    }
    size_t packed_len = 0, raw_len_exp = 0;
    uint8_t *packed = read_all(argv[1], &packed_len);
    uint8_t *expected = read_all(argv[2], &raw_len_exp);
    if (!packed || !expected || packed_len < 8u) {
        fprintf(stderr, "ERROR: failed to read inputs\n");
        return 1;
    }
    uint32_t hdr_raw = (uint32_t)packed[0] | ((uint32_t)packed[1] << 8) |
                       ((uint32_t)packed[2] << 16) | ((uint32_t)packed[3] << 24);
    uint32_t hdr_comp = (uint32_t)packed[4] | ((uint32_t)packed[5] << 8) |
                        ((uint32_t)packed[6] << 16) | ((uint32_t)packed[7] << 24);
    if (hdr_raw != raw_len_exp || hdr_comp + 8u != packed_len) {
        fprintf(stderr, "ERROR: header mismatch raw=%u (exp %zu), comp=%u (file %zu)\n",
                hdr_raw, raw_len_exp, hdr_comp, packed_len);
        return 1;
    }
    uint8_t *dst = (uint8_t *)calloc(1u, raw_len_exp + 16u);
    struct lzma_state *st = (struct lzma_state *)calloc(1u, sizeof(*st));
    g_st = st;
    uint8_t *end = r5_sfx_lzma_unpack(packed, dst);
    size_t got_len = (size_t)(end - dst);
    if (got_len != raw_len_exp || memcmp(dst, expected, raw_len_exp) != 0) {
        fprintf(stderr, "ERROR: LZMA1 decode mismatch (got %zu vs exp %zu)\n",
                got_len, raw_len_exp);
        return 1;
    }
    free(dst);
    free(st);
    free(packed);
    free(expected);
    return 0;
}
#endif
