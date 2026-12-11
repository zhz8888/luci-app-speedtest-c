#ifndef SPEEDTEST_HTTP_H
#define SPEEDTEST_HTTP_H

/*
 * Small HTTP/1.1 client used for the control plane, dovalid and the raw
 * download stream. Sockets are non-blocking and every wait is sliced so the
 * global stop flag is observed within a few hundred milliseconds. Requests
 * always send Connection: close, which keeps response parsing simple.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

#include "url.h"

/* Negative return codes shared by the HTTP helpers. */
#define HTTP_ERR_IO        (-1) /* socket/DNS failure */
#define HTTP_ERR_TIMEOUT   (-2) /* deadline expired */
#define HTTP_ERR_CANCELED  (-3) /* stop flag was set */
#define HTTP_ERR_PROTOCOL  (-4) /* malformed response or non-2xx status */
#define HTTP_ERR_TLS       (-5) /* handshake/verification failure */

typedef struct {
    int fd;                   /* connected socket, -1 when closed */
    void *tls;                /* tls_conn_t when scheme is https */
    int io_timeout_ms;        /* per-read/write inactivity timeout */
    unsigned char prebuf[8192]; /* body bytes read together with the headers */
    size_t prebuf_len;
} http_conn_t;

typedef struct {
    int status;               /* HTTP status code */
    long long content_length; /* -1 when the header is absent */
    bool chunked;             /* Transfer-Encoding: chunked */
} http_response_t;

void http_conn_init(http_conn_t *c);
void http_conn_close(http_conn_t *c);

/* Resolves, connects and (for https) handshakes. 0 on success. */
int http_connect(http_conn_t *c, const url_t *u, int connect_timeout_ms,
                 int io_timeout_ms, const char *ca_file,
                 const _Atomic bool *stop, char *err, size_t errlen);

/* Send helpers; 0 on success, negative HTTP_ERR_* on failure. */
int http_send_all(http_conn_t *c, const void *data, size_t len,
                  const _Atomic bool *stop);
int http_sendf(http_conn_t *c, const _Atomic bool *stop, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

/*
 * Reads the status line and headers (up to 64 KiB). Body bytes that arrived
 * with the headers are buffered in c->prebuf and returned by later reads.
 */
int http_read_headers(http_conn_t *c, http_response_t *r,
                      const _Atomic bool *stop, char *err, size_t errlen);
/* Returns bytes read, 0 on EOF, or a negative HTTP_ERR_*. */
int http_read_body(http_conn_t *c, void *buf, size_t len,
                   const _Atomic bool *stop);
/* Reads and discards up to limit body bytes; returns the count or an error. */
int http_discard(http_conn_t *c, size_t limit, const _Atomic bool *stop);

/* Small-body request helper. Sends Connection: close, requires a 2xx status
 * and stores the (chunk-decoded) body. */
int http_get(const char *raw_url, const char *ua, const char *extra_headers,
             const char *ca_file, int timeout_ms, size_t max_body,
             sbuf_t *body, int *status_out, const _Atomic bool *stop,
             char *err, size_t errlen);
/* POST with an empty body and caller-supplied headers (used for session release). */
int http_post_empty(const char *raw_url, const char *ua, const char *extra_headers,
                    const char *ca_file, int timeout_ms,
                    const _Atomic bool *stop, char *err, size_t errlen);

/* GET / and return the status code without reading the body. */
int http_probe(const url_t *u, const char *ua, int timeout_ms, const char *ca_file,
               const _Atomic bool *stop, int *status_out,
               char *err, size_t errlen);

#endif
