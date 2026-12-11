#ifndef SPEEDTEST_URL_H
#define SPEEDTEST_URL_H

#include <stdbool.h>
#include <stddef.h>

#include "util.h"

typedef struct {
    char scheme[8];
    char host[256];
    char port[8];
    char path[2048]; /* path plus query, never empty */
} url_t;

bool url_parse(const char *raw, url_t *u, char *err, size_t errlen);
bool url_build(const char *scheme, const char *host, const char *port,
               const char *path, char *out, size_t outlen);
bool url_normalize_base(const char *raw, char *out, size_t outlen,
                        char *err, size_t errlen);
bool url_valid_host(const char *host);
bool url_valid_port(const char *port);
bool url_is_https(const url_t *u);
void url_encode_append(sbuf_t *b, const char *value);

#endif