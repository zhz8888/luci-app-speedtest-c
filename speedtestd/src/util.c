/* Growable buffers, clocks, random bytes, strings and atomic file writes. */
#define _GNU_SOURCE
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/random.h>
#endif

/* Initializes an empty buffer with no allocation. */
void sbuf_init(sbuf_t *b)
{
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

/* Releases the backing allocation. */
void sbuf_free(sbuf_t *b)
{
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

/* Empties the buffer while keeping its allocation. */
void sbuf_reset(sbuf_t *b)
{
    b->len = 0;
    if (b->data != NULL)
        b->data[0] = '\0';
}

/* Ensures room for extra bytes plus the NUL terminator. */
bool sbuf_reserve(sbuf_t *b, size_t extra)
{
    if (extra > SIZE_MAX - b->len - 1)
        return false;
    size_t need = b->len + extra + 1;
    if (need <= b->cap)
        return true;
    size_t cap = b->cap ? b->cap : 128;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    char *p = realloc(b->data, cap);
    if (p == NULL)
        return false;
    b->data = p;
    b->cap = cap;
    return true;
}

/* Appends raw bytes and keeps the buffer NUL terminated. */
bool sbuf_append(sbuf_t *b, const void *data, size_t len)
{
    if (len == 0)
        return true;
    if (!sbuf_reserve(b, len))
        return false;
    memcpy(b->data + b->len, data, len);
    b->len += len;
    b->data[b->len] = '\0';
    return true;
}

/* Appends a NUL-terminated string. */
bool sbuf_append_str(sbuf_t *b, const char *s)
{
    return s != NULL && sbuf_append(b, s, strlen(s));
}

/* Appends one byte. */
bool sbuf_append_char(sbuf_t *b, char c)
{
    return sbuf_append(b, &c, 1);
}

/* Formats and appends printf-style output. */
bool sbuf_appendf(sbuf_t *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n < 0) {
        va_end(ap);
        return false;
    }
    if (!sbuf_reserve(b, (size_t)n)) {
        va_end(ap);
        return false;
    }
    vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
    return true;
}

/* Hands the buffer to the caller and resets the sbuf. */
char *sbuf_steal(sbuf_t *b)
{
    char *p = b->data;
    b->data = NULL;
    b->len = b->cap = 0;
    return p;
}

/* Monotonic milliseconds for timeouts and rate sampling. */
uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* Wall-clock seconds for protocol timestamps. */
int64_t unix_seconds(void)
{
    return (int64_t)time(NULL);
}

/* Sleeps for at least the requested time, retrying on EINTR. */
void sleep_ms(unsigned ms)
{
    struct timespec ts = {
        .tv_sec = ms / 1000u,
        .tv_nsec = (long)(ms % 1000u) * 1000000L,
    };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
        ;
}

/* Fills buf from getrandom()/urandom, with a PRNG fallback for tests. */
void rand_bytes(uint8_t *buf, size_t len)
{
    if (len == 0)
        return;
#ifdef __linux__
    size_t off = 0;
    while (off < len) {
        ssize_t n = getrandom(buf + off, len - off, 0);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
    if (off == len)
        return;
#endif
    FILE *f = fopen("/dev/urandom", "rb");
    if (f != NULL) {
        size_t n = fread(buf, 1, len, f);
        fclose(f);
        if (n == len)
            return;
    }
    static _Atomic uint64_t state;
    uint64_t s = atomic_load_explicit(&state, memory_order_relaxed);
    if (s == 0) {
        s = (uint64_t)time(NULL) ^ ((uint64_t)getpid() << 32) ^ (uintptr_t)buf;
        if (s == 0)
            s = 0x9e3779b97f4a7c15ull;
    }
    for (size_t i = 0; i < len; i++) {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        buf[i] = (uint8_t)(s >> 24);
    }
    atomic_store_explicit(&state, s, memory_order_relaxed);
}

/* Writes nchars lowercase hex digits plus a NUL terminator. */
void rand_hex(char *out, size_t nchars)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < nchars; i += 2) {
        uint8_t b;
        rand_bytes(&b, 1);
        out[i] = digits[b >> 4];
        if (i + 1 < nchars)
            out[i + 1] = digits[b & 0x0f];
    }
    out[nchars] = '\0';
}

/* Writes nchars uppercase hex digits (CAICT device id format). */
void rand_hex_upper(char *out, size_t nchars)
{
    rand_hex(out, nchars);
    for (size_t i = 0; i < nchars; i++)
        out[i] = (char)toupper((unsigned char)out[i]);
}

/* Duplicates a string, tolerating NULL. */
char *st_strdup(const char *s)
{
    if (s == NULL)
        return NULL;
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (p != NULL)
        memcpy(p, s, n + 1);
    return p;
}

/* Duplicates at most n bytes of a string. */
char *st_strndup(const char *s, size_t n)
{
    char *p = malloc(n + 1);
    if (p == NULL)
        return NULL;
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

/* Trims leading and trailing ASCII whitespace in place. */
void st_trim(char *s)
{
    if (s == NULL)
        return;
    char *start = s;
    while (*start != '\0' && isspace((unsigned char)*start))
        start++;
    if (start != s)
        memmove(s, start, strlen(start) + 1);
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1]))
        s[--n] = '\0';
}

/* Returns true when s starts with prefix. */
bool st_has_prefix(const char *s, const char *prefix)
{
    return s != NULL && prefix != NULL && strncmp(s, prefix, strlen(prefix)) == 0;
}

/* Returns true when s ends with suffix. */
bool st_has_suffix(const char *s, const char *suffix)
{
    if (s == NULL || suffix == NULL)
        return false;
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcmp(s + n - m, suffix) == 0;
}

/* Case-insensitive ASCII equality; NULL only equals NULL. */
bool st_ieq(const char *a, const char *b)
{
    if (a == NULL || b == NULL)
        return a == b;
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return false;
        a++;
        b++;
    }
    return *a == *b;
}

/* Parses a complete decimal int; returns 0 on success. */
int st_parse_int(const char *s, int *out)
{
    if (s == NULL || *s == '\0')
        return -1;
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < INT32_MIN || v > INT32_MAX)
        return -1;
    *out = (int)v;
    return 0;
}

/* Parses a complete decimal int64; returns 0 on success. */
int st_parse_i64(const char *s, int64_t *out)
{
    if (s == NULL || *s == '\0')
        return -1;
    char *end = NULL;
    errno = 0;
    long long v = strtoll(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0')
        return -1;
    *out = (int64_t)v;
    return 0;
}

/* Creates every missing directory component. */
bool mkdir_p(const char *path, mode_t mode)
{
    if (path == NULL || *path == '\0')
        return false;
    char buf[PATH_MAX];
    if (strlen(path) >= sizeof(buf))
        return false;
    strcpy(buf, path);
    size_t n = strlen(buf);
    while (n > 1 && buf[n - 1] == '/')
        buf[--n] = '\0';
    for (char *p = buf + 1; *p != '\0'; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (mkdir(buf, mode) != 0 && errno != EEXIST)
            return false;
        *p = '/';
    }
    if (mkdir(buf, mode) != 0 && errno != EEXIST)
        return false;
    return true;
}

/* Returns a malloc'ed dirname; the caller frees it. */
char *path_dirname(const char *path)
{
    if (path == NULL)
        return NULL;
    const char *slash = strrchr(path, '/');
    if (slash == NULL)
        return st_strdup(".");
    if (slash == path)
        return st_strdup("/");
    return st_strndup(path, (size_t)(slash - path));
}

/* Writes a temp file, fsyncs and renames it over path. */
bool write_file_atomic(const char *path, const char *data, size_t len,
                       char *err, size_t errlen)
{
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        snprintf(err, errlen, "state path too long");
        return false;
    }
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        snprintf(err, errlen, "open %s: %s", tmp, strerror(errno));
        return false;
    }
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            snprintf(err, errlen, "write %s: %s", tmp, strerror(errno));
            close(fd);
            unlink(tmp);
            return false;
        }
        off += (size_t)w;
    }
    if (fsync(fd) != 0 && errno != EINVAL) {
        snprintf(err, errlen, "fsync %s: %s", tmp, strerror(errno));
        close(fd);
        unlink(tmp);
        return false;
    }
    if (close(fd) != 0) {
        snprintf(err, errlen, "close %s: %s", tmp, strerror(errno));
        unlink(tmp);
        return false;
    }
    if (rename(tmp, path) != 0) {
        snprintf(err, errlen, "rename %s: %s", tmp, strerror(errno));
        unlink(tmp);
        return false;
    }
    return true;
}