#ifndef SPEEDTEST_MD5_H
#define SPEEDTEST_MD5_H

/*
 * MD5 (RFC 1321) used only for the CAICT dovalid token formula. The protocol
 * requires MD5, so this is not a security-sensitive hash choice.
 */

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t state[4];        /* running A/B/C/D words */
    uint64_t count;           /* total bytes processed */
    unsigned char buffer[64]; /* partial block waiting for the next update */
    size_t buffer_len;        /* bytes currently in buffer */
} md5_ctx;

void md5_init(md5_ctx *ctx);
/* May be called repeatedly; data is streamed into 64-byte blocks. */
void md5_update(md5_ctx *ctx, const void *data, size_t len);
/* Finalizes the context and writes the 16-byte digest. */
void md5_final(md5_ctx *ctx, unsigned char digest[16]);
/* One-shot helper: writes 32 lowercase hex digits plus a NUL terminator. */
void md5_hex(const void *data, size_t len, char out[33]);

#endif
