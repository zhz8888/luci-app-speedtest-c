#ifndef SPEEDTEST_TLS_H
#define SPEEDTEST_TLS_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

/* TLS backend selection is compile-time: HAVE_MBEDTLS enables verification
 * against the CA bundle; otherwise only http:// URLs work. */

bool tls_available(void);
int tls_init(const char *ca_file, char *err, size_t errlen);
void tls_cleanup(void);

void *tls_connect(int fd, const char *host, int timeout_ms,
                  const _Atomic bool *stop, char *err, size_t errlen);

/* Return bytes transferred, 0 on EOF, -1 on error, -2 on timeout,
 * -3 when the caller asked to stop. */
int tls_read(void *conn, void *buf, size_t len, int timeout_ms,
             const _Atomic bool *stop);
int tls_write(void *conn, const void *buf, size_t len, int timeout_ms,
              const _Atomic bool *stop);
void tls_close(void *conn);

#endif