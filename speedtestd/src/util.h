#ifndef SPEEDTEST_UTIL_H
#define SPEEDTEST_UTIL_H

/*
 * Small shared primitives: growable buffers, clocks, random bytes, string
 * helpers and the atomic state-file writer. Everything here is independent of
 * the CAICT protocol so it can be reused by the tests.
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>
#include <sys/types.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

/* Portable min/max for arithmetic types; arguments are evaluated twice. */
#define st_min(a, b) ((a) < (b) ? (a) : (b))
#define st_max(a, b) ((a) > (b) ? (a) : (b))

/*
 * Growable byte buffer. `data` is always NUL terminated when non-NULL, so it
 * can be handed to string APIs; `len` excludes the terminator. Append failures
 * leave the buffer usable. Raw appends fail on growth/allocation failure;
 * sbuf_appendf() can also fail on formatting or size overflow.
 */
typedef struct {
    char *data;   /* heap buffer, NULL until the first append */
    size_t len;   /* used bytes, excluding the trailing NUL */
    size_t cap;   /* allocated bytes, including the trailing NUL */
} sbuf_t;

void sbuf_init(sbuf_t *b);
void sbuf_free(sbuf_t *b);
void sbuf_reset(sbuf_t *b); /* keeps the allocation, sets len to 0 */
bool sbuf_reserve(sbuf_t *b, size_t extra);
bool sbuf_append(sbuf_t *b, const void *data, size_t len);
bool sbuf_append_str(sbuf_t *b, const char *s);
bool sbuf_append_char(sbuf_t *b, char c);
bool sbuf_appendf(sbuf_t *b, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
/* Transfers ownership of the buffer to the caller and resets the sbuf. */
char *sbuf_steal(sbuf_t *b);

/* Monotonic milliseconds for deadlines; wall-clock seconds for protocol fields. */
uint64_t mono_ms(void);
int64_t unix_seconds(void);
void sleep_ms(unsigned ms);

/*
 * Random bytes from getrandom() or /dev/urandom. The PRNG fallback exists only
 * so a constrained test environment still produces distinct device IDs; it is
 * not used for secrets.
 */
void rand_bytes(uint8_t *buf, size_t len);
/* Writes nchars lowercase hex digits plus a NUL terminator. */
void rand_hex(char *out, size_t nchars);
/* Same as rand_hex() but uppercase, matching the CAICT device ID format. */
void rand_hex_upper(char *out, size_t nchars);

/* strdup()/strndup() that are safe to call with NULL (return NULL). */
char *st_strdup(const char *s);
char *st_strndup(const char *s, size_t n);
/* Trims leading/trailing ASCII whitespace in place. */
void st_trim(char *s);
bool st_has_prefix(const char *s, const char *prefix);
bool st_has_suffix(const char *s, const char *suffix);
/* Case-insensitive ASCII comparison; NULL compares equal only to NULL. */
bool st_ieq(const char *a, const char *b);
/* Strict decimal parsers: the whole string must be consumed. Return 0 on success. */
int st_parse_int(const char *s, int *out);
int st_parse_i64(const char *s, int64_t *out);

/* Creates every missing directory component; existing directories are fine. */
bool mkdir_p(const char *path, mode_t mode);
/* Returns a malloc'ed dirname; the caller frees it. */
char *path_dirname(const char *path);
/*
 * Writes `len` bytes to path.tmp, fsyncs, then rename()s over `path` so readers
 * never observe a partial state file. Files are created with mode 0600.
 */
bool write_file_atomic(const char *path, const char *data, size_t len,
                       char *err, size_t errlen);

/* Relaxed read of the global cancellation flag; NULL means "never stop". */
static inline bool stop_requested(const _Atomic bool *flag)
{
    return flag != NULL && atomic_load_explicit(flag, memory_order_relaxed);
}

#endif
