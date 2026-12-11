#ifndef SPEEDTEST_HTTP_H
#define SPEEDTEST_HTTP_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

#include "url.h"

#define HTTP_ERR_IO        (-1)
#define HTTP_ERR_TIMEOUT   (-2)
#define HTTP_ERR_CANCELED  (-3)
#define HTTP_ERR_PROTOCOL  (-4)
#define HTTP_ERR_TLS       (-5)

typedef struct {
    int fd;
    void *tls;
    int io_timeout_ms;
    unsigned char prebuf[8192];
    size_t prebuf_len;
} http_conn_t;

typedef struct {
    int status;
    long long content_length; /* -1 when absent */
    bool chunked;
} http_response_t;

void http_conn_init(http_conn_t *c);
void http_conn_close(http_conn_t *c);

int http_connect(http_conn_t *c, const url_t *u, int connect_timeout_ms,
                 int io_timeout_ms, const char *ca_file,
                 const _Atomic bool *stop, char *err, size_t errlen);

int http_send_all(http_conn_t *c, const void *data, size_t len,
                  const _Atomic bool *stop);
int http_sendf(http_conn_t *c, const _Atomic bool *stop, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

int http_read_headers(http_conn_t *c, http_response_t *r,
                      const _Atomic bool *stop, char *err, size_t errlen);
int http_read_body(http_conn_t *c, void *buf, size_t len,
                   const _Atomic bool *stop);
int http_discard(http_conn_t *c, size_t limit, const _Atomic bool *stop);

/* Small-body request helper. Sends Connection: close, requires a 2xx status
 * and stores the (chunk-decoded) body. */
int http_get(const char *raw_url, const char *ua, const char *extra_headers,
             const char *ca_file, int timeout_ms, size_t max_body,
             sbuf_t *body, int *status_out, const _Atomic bool *stop,
             char *err, size_t errlen);
int http_post_empty(const char *raw_url, const char *ua, const char *extra_headers,
                    const char *ca_file, int timeout_ms,
                    const _Atomic bool *stop, char *err, size_t errlen);

/* GET / and return the status code without reading the body. */
int http_probe(const url_t *u, const char *ua, int timeout_ms, const char *ca_file,
               const _Atomic bool *stop, int *status_out,
               char *err, size_t errlen);

#endif