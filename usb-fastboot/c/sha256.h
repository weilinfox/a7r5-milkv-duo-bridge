/* SPDX-License-Identifier: MIT */
#ifndef R5_SHA256_H
#define R5_SHA256_H

#include <stddef.h>
#include <stdint.h>

#define SHA256_DIGEST_LEN 32U
#define SHA256_HEX_LEN    65U /* 64 hex chars + NUL */

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  buf[64];
    size_t   buflen;
} sha256_ctx_t;

void sha256_init(sha256_ctx_t *ctx);
void sha256_update(sha256_ctx_t *ctx, const uint8_t *data, size_t len);
void sha256_final(sha256_ctx_t *ctx, uint8_t digest[SHA256_DIGEST_LEN]);
void sha256_buffer(const uint8_t *data, size_t len, uint8_t digest[SHA256_DIGEST_LEN]);
void sha256_to_hex(const uint8_t digest[SHA256_DIGEST_LEN], char hex[SHA256_HEX_LEN]);

/* Returns 1 if hex is exactly 64 lowercase hexadecimal chars, 0 otherwise. */
int sha256_is_valid_hex(const char *hex);

/* Constant-time comparison of two 64-char hex strings. Returns 1 if equal, 0 otherwise. */
int sha256_hex_equal(const char *a, const char *b);

#endif /* R5_SHA256_H */
