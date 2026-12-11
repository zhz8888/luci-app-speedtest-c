#ifndef SPEEDTEST_URL_H
#define SPEEDTEST_URL_H

/*
 * Minimal URL handling for the HTTP client and the control-plane base URL.
 * Only http and https are accepted; userinfo and invalid hosts/ports are
 * rejected. Fragments are accepted, stripped, and excluded from the stored
 * path/query.
 */

#include <stdbool.h>
#include <stddef.h>

#include "util.h"

typedef struct {
    char scheme[8];   /* "http" or "https", lowercased */
    char host[256];   /* hostname or literal IP without brackets */
    char port[8];     /* decimal port, defaulted from the scheme */
    char path[2048];  /* path plus query, always starts with '/', never empty */
} url_t;

/* Parses `raw`; on failure writes a short reason to err. */
bool url_parse(const char *raw, url_t *u, char *err, size_t errlen);
/* Joins scheme/host/port/path; IPv6 hosts are bracketed automatically. */
bool url_build(const char *scheme, const char *host, const char *port,
               const char *path, char *out, size_t outlen);
/* Parses and rebuilds scheme://host:port, dropping any path or query. */
bool url_normalize_base(const char *raw, char *out, size_t outlen,
                        char *err, size_t errlen);
/* Accepts IPv4/IPv6 literals and RFC 1035 hostnames; no underscores. */
bool url_valid_host(const char *host);
/* Decimal 1..65535 only. */
bool url_valid_port(const char *port);
bool url_is_https(const url_t *u);
/* RFC 3986 query escaping: unreserved bytes stay, space becomes '+'. */
void url_encode_append(sbuf_t *b, const char *value);

#endif
