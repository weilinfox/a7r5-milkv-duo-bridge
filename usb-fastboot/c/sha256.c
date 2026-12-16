/*
 * SPDX-License-Identifier: MIT
 *
 * Standalone FIPS 180-4 SHA-256 implementation (zero external dependencies).
 * Designed for static musl libc builds on Milk-V Duo (CV1800B / Duo 256M).
 */
#include "sha256.h"

#include <string.h>

static const uint32_t K[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

static inline uint32_t rotr32(uint32_t x, unsigned int n) {
    return (x >> n) | (x << (32U - n));
}

static void sha256_transform(sha256_ctx_t *ctx, const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = ctx->state[0];
    uint32_t b = ctx->state[1];
    uint32_t c = ctx->state[2];
    uint32_t d = ctx->state[3];
    uint32_t e = ctx->state[4];
    uint32_t f = ctx->state[5];
    uint32_t g = ctx->state[6];
    uint32_t h = ctx->state[7];

    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + K[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    ctx->state[5] += f;
    ctx->state[6] += g;
    ctx->state[7] += h;
}

void sha256_init(sha256_ctx_t *ctx) {
    if (ctx == NULL) {
        return;
    }
    ctx->state[0] = 0x6a09e667U;
    ctx->state[1] = 0xbb67ae85U;
    ctx->state[2] = 0x3c6ef372U;
    ctx->state[3] = 0xa54ff53aU;
    ctx->state[4] = 0x510e527fU;
    ctx->state[5] = 0x9b05688cU;
    ctx->state[6] = 0x1f83d9abU;
    ctx->state[7] = 0x5be0cd19U;
    ctx->bitlen = 0;
    ctx->buflen = 0;
}

void sha256_update(sha256_ctx_t *ctx, const uint8_t *data, size_t len) {
    if (ctx == NULL || len == 0U || data == NULL) {
        return;
    }
    size_t i = 0;
    if (ctx->buflen > 0) {
        size_t need = 64U - ctx->buflen;
        size_t take = len < need ? len : need;
        memcpy(ctx->buf + ctx->buflen, data, take);
        ctx->buflen += take;
        i += take;
        if (ctx->buflen == 64U) {
            sha256_transform(ctx, ctx->buf);
            ctx->bitlen += 512U;
            ctx->buflen = 0;
        }
    }
    while (i + 64U <= len) {
        sha256_transform(ctx, data + i);
        ctx->bitlen += 512U;
        i += 64U;
    }
    if (i < len) {
        ctx->buflen = len - i;
        memcpy(ctx->buf, data + i, ctx->buflen);
    }
}

void sha256_final(sha256_ctx_t *ctx, uint8_t digest[SHA256_DIGEST_LEN]) {
    if (ctx == NULL || digest == NULL) {
        return;
    }
    uint64_t total_bits = ctx->bitlen + ((uint64_t)ctx->buflen * 8U);
    size_t i = ctx->buflen;

    ctx->buf[i++] = 0x80U;
    if (i > 56U) {
        while (i < 64U) {
            ctx->buf[i++] = 0x00U;
        }
        sha256_transform(ctx, ctx->buf);
        i = 0;
    }
    while (i < 56U) {
        ctx->buf[i++] = 0x00U;
    }

    for (int b = 7; b >= 0; b--) {
        ctx->buf[56 + (7 - b)] = (uint8_t)((total_bits >> (b * 8)) & 0xffU);
    }
    sha256_transform(ctx, ctx->buf);

    for (int s = 0; s < 8; s++) {
        digest[s * 4]     = (uint8_t)((ctx->state[s] >> 24) & 0xffU);
        digest[s * 4 + 1] = (uint8_t)((ctx->state[s] >> 16) & 0xffU);
        digest[s * 4 + 2] = (uint8_t)((ctx->state[s] >> 8) & 0xffU);
        digest[s * 4 + 3] = (uint8_t)(ctx->state[s] & 0xffU);
    }

    memset(ctx, 0, sizeof(*ctx));
}

void sha256_buffer(const uint8_t *data, size_t len, uint8_t digest[SHA256_DIGEST_LEN]) {
    if (digest == NULL) {
        return;
    }
    sha256_ctx_t ctx;
    sha256_init(&ctx);
    if (len > 0 && data != NULL) {
        sha256_update(&ctx, data, len);
    }
    sha256_final(&ctx, digest);
}

void sha256_to_hex(const uint8_t digest[SHA256_DIGEST_LEN], char hex[SHA256_HEX_LEN]) {
    if (digest == NULL || hex == NULL) {
        return;
    }
    static const char LUT[] = "0123456789abcdef";
    for (size_t i = 0; i < SHA256_DIGEST_LEN; i++) {
        hex[i * 2]     = LUT[(digest[i] >> 4) & 0x0fU];
        hex[i * 2 + 1] = LUT[digest[i] & 0x0fU];
    }
    hex[64] = '\0';
}

int sha256_is_valid_hex(const char *hex) {
    if (hex == NULL) {
        return 0;
    }
    for (size_t i = 0; i < 64U; i++) {
        char c = hex[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return 0;
        }
    }
    return hex[64] == '\0';
}

int sha256_hex_equal(const char *a, const char *b) {
    if (!sha256_is_valid_hex(a) || !sha256_is_valid_hex(b)) {
        return 0;
    }
    unsigned char diff = 0;
    for (size_t i = 0; i < 64U; i++) {
        diff |= (unsigned char)(a[i] ^ b[i]);
    }
    return diff == 0;
}
