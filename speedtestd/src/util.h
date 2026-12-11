#ifndef SPEEDTEST_UTIL_H
#define SPEEDTEST_UTIL_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>
#include <sys/types.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define st_min(a, b) ((a) < (b) ? (a) : (b))
#define st_max(a, b) ((a) > (b) ? (a) : (b))

/* Growable byte buffer. All appends return false on allocation failure. */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} sbuf_t;

void sbuf_init(sbuf_t *b);
void sbuf_free(sbuf_t *b);
void sbuf_reset(sbuf_t *b);
bool sbuf_reserve(sbuf_t *b, size_t extra);
bool sbuf_append(sbuf_t *b, const void *data, size_t len);
bool sbuf_append_str(sbuf_t *b, const char *s);
bool sbuf_append_char(sbuf_t *b, char c);
bool sbuf_appendf(sbuf_t *b, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
char *sbuf_steal(sbuf_t *b);

/* Monotonic milliseconds and wall-clock seconds. */
uint64_t mono_ms(void);
int64_t unix_seconds(void);
void sleep_ms(unsigned ms);

/* Random bytes; falls back to a PRNG only when the kernel source fails. */
void rand_bytes(uint8_t *buf, size_t len);
void rand_hex(char *out, size_t nchars);
void rand_hex_upper(char *out, size_t nchars);

char *st_strdup(const char *s);
char *st_strndup(const char *s, size_t n);
void st_trim(char *s);
bool st_has_prefix(const char *s, const char *prefix);
bool st_has_suffix(const char *s, const char *suffix);
bool st_ieq(const char *a, const char *b);
int st_parse_int(const char *s, int *out);
int st_parse_i64(const char *s, int64_t *out);

bool mkdir_p(const char *path, mode_t mode);
char *path_dirname(const char *path);
bool write_file_atomic(const char *path, const char *data, size_t len,
                       char *err, size_t errlen);

static inline bool stop_requested(const _Atomic bool *flag)
{
    return flag != NULL && atomic_load_explicit(flag, memory_order_relaxed);
}

#endif