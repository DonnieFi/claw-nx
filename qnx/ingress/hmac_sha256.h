#ifndef CLAWX_HMAC_SHA256_H
#define CLAWX_HMAC_SHA256_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CLAWX_SHA256_BYTES 32
#define CLAWX_SHA256_HEX_LEN 64

void clawx_sha256(const uint8_t *data, size_t len, uint8_t out[CLAWX_SHA256_BYTES]);
void clawx_hmac_sha256(
    const uint8_t *key,
    size_t key_len,
    const uint8_t *msg,
    size_t msg_len,
    uint8_t out[CLAWX_SHA256_BYTES]
);
void clawx_hmac_sha256_hex(
    const uint8_t *key,
    size_t key_len,
    const uint8_t *msg,
    size_t msg_len,
    char hex_out[CLAWX_SHA256_HEX_LEN + 1]
);
bool clawx_ct_eq_hex(const char *a, const char *b, size_t len);

#endif
