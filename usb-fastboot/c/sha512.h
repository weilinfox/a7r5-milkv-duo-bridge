/*
 * SPDX-License-Identifier: MIT
 *
 * Self-contained FIPS 180-4 SHA-512 implementation (zero external dependencies).
 * Used alongside SHA-256 for unconditional dual-algorithm wire-vs-disk readback
 * verification on Milk-V Duo (64-bit RISC-V).
 */
#ifndef R5_SHA512_H
#define R5_SHA512_H

#include <stddef.h>
#include <stdint.h>

#define SHA512_DIGEST_LEN 64U
#define SHA512_HEX_LEN    129U /* 128 hex chars + NUL */

typedef struct {
    uint64_t state[8];
    uint64_t bitlen_lo;
    uint64_t bitlen_hi;
    uint8_t  buf[128];
    size_t   buflen;
} sha512_ctx_t;

void sha512_init(sha512_ctx_t *ctx);
void sha512_update(sha512_ctx_t *ctx, const uint8_t *data, size_t len);
void sha512_final(sha512_ctx_t *ctx, uint8_t digest[SHA512_DIGEST_LEN]);

void sha512_buffer(const uint8_t *data, size_t len, uint8_t digest[SHA512_DIGEST_LEN]);
void sha512_to_hex(const uint8_t digest[SHA512_DIGEST_LEN], char hex[SHA512_HEX_LEN]);

#endif /* R5_SHA512_H */
