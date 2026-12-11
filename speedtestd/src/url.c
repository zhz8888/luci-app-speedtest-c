/* URL parsing, validation and RFC 3986 query escaping. */
#include "url.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>

/* Copies a bounded string field, rejecting empty or oversized input. */
static bool copy_field(char *dst, size_t dstlen, const char *src, size_t srclen)
{
    if (srclen == 0 || srclen >= dstlen)
        return false;
    memcpy(dst, src, srclen);
    dst[srclen] = '\0';
    return true;
}

/* Only http and https are accepted. */
static bool scheme_supported(const char *scheme)
{
    return strcmp(scheme, "http") == 0 || strcmp(scheme, "https") == 0;
}

/* Validates IPv4/IPv6 literals and RFC 1035 hostnames. */
bool url_valid_host(const char *host)
{
    if (host == NULL || *host == '\0')
        return false;
    unsigned char addr[16];
    if (inet_pton(AF_INET, host, addr) == 1)
        return true;
    if (inet_pton(AF_INET6, host, addr) == 1)
        return true;

    size_t len = strlen(host);
    if (len > 253)
        return false;
    if (host[len - 1] == '.')
        len--;
    if (len == 0)
        return false;
    size_t label = 0;
    for (size_t i = 0; i < len; i++) {
        char c = host[i];
        if (c == '.') {
            if (label == 0 || host[i - 1] == '-')
                return false;
            label = 0;
            continue;
        }
        if (!(isalnum((unsigned char)c) || c == '-'))
            return false;
        if (label == 0 && c == '-')
            return false;
        if (++label > 63)
            return false;
    }
    return label > 0 && host[len - 1] != '-';
}

/* Validates a decimal port in 1..65535. */
bool url_valid_port(const char *port)
{
    if (port == NULL || *port == '\0')
        return false;
    int value = 0;
    for (const char *p = port; *p != '\0'; p++) {
        if (!isdigit((unsigned char)*p))
            return false;
        value = value * 10 + (*p - '0');
        if (value > 65535)
            return false;
    }
    return value > 0;
}

/* Parses scheme, authority, port and path; rejects userinfo. */
bool url_parse(const char *raw, url_t *u, char *err, size_t errlen)
{
    memset(u, 0, sizeof(*u));
    if (raw == NULL) {
        snprintf(err, errlen, "empty URL");
        return false;
    }
    char buf[4096];
    if (strlen(raw) >= sizeof(buf)) {
        snprintf(err, errlen, "URL too long");
        return false;
    }
    strcpy(buf, raw);
    st_trim(buf);

    char *sep = strstr(buf, "://");
    if (sep == NULL) {
        snprintf(err, errlen, "URL has no scheme");
        return false;
    }
    *sep = '\0';
    for (char *p = buf; *p != '\0'; p++)
        *p = (char)tolower((unsigned char)*p);
    if (!scheme_supported(buf)) {
        snprintf(err, errlen, "unsupported URL scheme");
        return false;
    }
    if (!copy_field(u->scheme, sizeof(u->scheme), buf, strlen(buf))) {
        snprintf(err, errlen, "invalid URL scheme");
        return false;
    }

    char *authority = sep + 3;
    char *end = authority;
    while (*end != '\0' && *end != '/' && *end != '?' && *end != '#')
        end++;
    char saved = *end;
    *end = '\0';
    if (*authority == '\0' || strchr(authority, '@') != NULL) {
        snprintf(err, errlen, "invalid URL authority");
        return false;
    }

    if (*authority == '[') {
        char *close = strchr(authority, ']');
        if (close == NULL) {
            snprintf(err, errlen, "unterminated IPv6 literal");
            return false;
        }
        if (!copy_field(u->host, sizeof(u->host), authority + 1,
                        (size_t)(close - authority - 1))) {
            snprintf(err, errlen, "invalid IPv6 literal");
            return false;
        }
        unsigned char addr[16];
        if (inet_pton(AF_INET6, u->host, addr) != 1) {
            snprintf(err, errlen, "invalid IPv6 literal");
            return false;
        }
        if (close[1] == ':') {
            if (!copy_field(u->port, sizeof(u->port), close + 2, strlen(close + 2))) {
                snprintf(err, errlen, "invalid URL port");
                return false;
            }
        } else if (close[1] != '\0') {
            snprintf(err, errlen, "invalid URL authority");
            return false;
        }
    } else {
        char *colon = strchr(authority, ':');
        if (colon != NULL) {
            if (strchr(colon + 1, ':') != NULL) {
                snprintf(err, errlen, "IPv6 literals need brackets");
                return false;
            }
            if (!copy_field(u->host, sizeof(u->host), authority,
                            (size_t)(colon - authority)) ||
                !copy_field(u->port, sizeof(u->port), colon + 1, strlen(colon + 1))) {
                snprintf(err, errlen, "invalid URL authority");
                return false;
            }
        } else if (!copy_field(u->host, sizeof(u->host), authority, strlen(authority))) {
            snprintf(err, errlen, "invalid URL host");
            return false;
        }
    }
    *end = saved;

    if (!url_valid_host(u->host)) {
        snprintf(err, errlen, "invalid URL host");
        return false;
    }
    if (u->port[0] == '\0') {
        snprintf(u->port, sizeof(u->port), "%s",
                 strcmp(u->scheme, "https") == 0 ? "443" : "80");
    }
    if (!url_valid_port(u->port)) {
        snprintf(err, errlen, "invalid URL port");
        return false;
    }

    char *path = end;
    if (saved == '#') {
        path = end; /* fragment only: default path below */
    } else {
        char *hash = strchr(path, '#');
        if (hash != NULL)
            *hash = '\0';
    }
    if (strlen(path) >= sizeof(u->path)) {
        snprintf(err, errlen, "URL path too long");
        return false;
    }
    if (*path == '\0') {
        strcpy(u->path, "/");
    } else if (*path == '?') {
        u->path[0] = '/';
        strcpy(u->path + 1, path);
    } else {
        strcpy(u->path, path);
    }
    return true;
}

/* Joins URL components, bracketing IPv6 hosts. */
bool url_build(const char *scheme, const char *host, const char *port,
               const char *path, char *out, size_t outlen)
{
    bool v6 = strchr(host, ':') != NULL;
    int n = snprintf(out, outlen, "%s://%s%s%s:%s%s", scheme,
                     v6 ? "[" : "", host, v6 ? "]" : "", port,
                     path != NULL ? path : "");
    return n > 0 && (size_t)n < outlen;
}

/* Parses a base URL and rebuilds scheme://host:port. */
bool url_normalize_base(const char *raw, char *out, size_t outlen,
                        char *err, size_t errlen)
{
    url_t u;
    if (!url_parse(raw, &u, err, errlen))
        return false;
    return url_build(u.scheme, u.host, u.port, "", out, outlen);
}

/* Returns true for https URLs. */
bool url_is_https(const url_t *u)
{
    return strcmp(u->scheme, "https") == 0;
}

/* Appends RFC 3986 query escaping (space becomes +). */
void url_encode_append(sbuf_t *b, const char *value)
{
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)value; *p != '\0'; p++) {
        unsigned char c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            sbuf_append_char(b, (char)c);
        } else if (c == ' ') {
            sbuf_append_char(b, '+');
        } else {
            char enc[3] = { '%', hex[c >> 4], hex[c & 0x0f] };
            sbuf_append(b, enc, 3);
        }
    }
}