/*
 * SPDX-License-Identifier: MIT
 *
 * sha256.h - Standalone FIPS 180-4 SHA-256 implementation (zero dependencies).
 */

#ifndef DUO_SHA256_H
#define DUO_SHA256_H

#include <stddef.h>
#include <stdint.h>

#define SHA256_DIGEST_SIZE 32U
#define SHA256_HEX_SIZE    65U /* 64 hex chars + NUL */

typedef struct {
    uint32_t state[8];
    uint64_t bitcount;
    uint8_t  buffer[64];
    size_t   buflen;
} sha256_ctx_t;

void sha256_init(sha256_ctx_t *ctx);
void sha256_update(sha256_ctx_t *ctx, const uint8_t *data, size_t len);
void sha256_final(sha256_ctx_t *ctx, uint8_t digest[SHA256_DIGEST_SIZE]);
void sha256_compute(const uint8_t *data, size_t len, uint8_t digest[SHA256_DIGEST_SIZE]);
void sha256_to_hex(const uint8_t digest[SHA256_DIGEST_SIZE], char hex_out[SHA256_HEX_SIZE]);
int  sha256_verify_hex(const uint8_t *data, size_t len, const char *expected_hex,
                       char actual_hex_out[SHA256_HEX_SIZE]);

#endif /* DUO_SHA256_H */
