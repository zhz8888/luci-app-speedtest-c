#ifndef SPEEDTEST_TLS_H
#define SPEEDTEST_TLS_H

/*
 * TLS backend for the HTTPS control plane. HAVE_MBEDTLS enables a verified
 * mbedTLS implementation (CA bundle + SNI + hostname check); without it only
 * http:// URLs work and every TLS entry point fails with a clear error.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

bool tls_available(void);
/* Loads the CA bundle and initializes the RNG. Idempotent; 0 on success. */
int tls_init(const char *ca_file, char *err, size_t errlen);
void tls_cleanup(void);

/*
 * Wraps an already connected, non-blocking fd. Performs the handshake with
 * certificate verification and returns an opaque connection, or NULL with a
 * message in err. The fd remains owned by the caller.
 */
void *tls_connect(int fd, const char *host, int timeout_ms,
                  const _Atomic bool *stop, char *err, size_t errlen);

/* Return bytes transferred, 0 on EOF, -1 on error, -2 on timeout,
 * -3 when the caller asked to stop. */
int tls_read(void *conn, void *buf, size_t len, int timeout_ms,
             const _Atomic bool *stop);
int tls_write(void *conn, const void *buf, size_t len, int timeout_ms,
              const _Atomic bool *stop);
/* Sends close_notify (best effort) and frees the TLS context, not the fd. */
void tls_close(void *conn);

#endif
