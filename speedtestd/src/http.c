/* HTTP/1.1 client with poll-based deadlines and cancellation. */
#define _GNU_SOURCE
#include "http.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "tls.h"

/* Refuse absurd header blocks before allocating further. */
#define MAX_HEADER_BYTES (64 * 1024)

/* Initializes a connection with no socket. */
void http_conn_init(http_conn_t *c)
{
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    c->io_timeout_ms = 10000;
}

/* Closes TLS and the socket; safe to call twice. */
void http_conn_close(http_conn_t *c)
{
    if (c == NULL)
        return;
    if (c->tls != NULL) {
        tls_close(c->tls);
        c->tls = NULL;
    }
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    c->prebuf_len = 0;
}

/* Returns 1 when ready, -2 on deadline, -3 when canceled, or -1 on error.
 * Polls in slices until one of those outcomes occurs. */
static int wait_fd(int fd, short events, int slice_ms, const _Atomic bool *stop,
                   uint64_t deadline)
{
    for (;;) {
        if (stop_requested(stop))
            return HTTP_ERR_CANCELED;
        uint64_t now = mono_ms();
        if (now >= deadline)
            return HTTP_ERR_TIMEOUT;
        int wait = (int)st_min((uint64_t)slice_ms, deadline - now);
        struct pollfd pfd = { .fd = fd, .events = events };
        int rc = poll(&pfd, 1, wait);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            return HTTP_ERR_IO;
        }
        if (rc == 0)
            continue;
        return 1;
    }
}

/* Switches the socket to non-blocking mode. */
static int set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

typedef struct {
    char *host;
    char *port;
    struct addrinfo *res;
    int gai;
    pthread_mutex_t lock;
    bool done;
    bool abandoned;
} dns_request_t;

/*
 * Runs getaddrinfo() on a helper thread and publishes res/gai under lock.
 * If abandoned, frees the result, host/port strings, and request here;
 * otherwise the joining caller owns the request and result.
 */
static void *dns_worker(void *arg)
{
    dns_request_t *req = arg;
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    int gai = getaddrinfo(req->host, req->port, &hints, &res);

    pthread_mutex_lock(&req->lock);
    bool abandoned = req->abandoned;
    if (!abandoned) {
        req->res = res;
        req->gai = gai;
        req->done = true;
    }
    pthread_mutex_unlock(&req->lock);
    free(req->host);
    free(req->port);
    if (abandoned) {
        freeaddrinfo(res);
        free(req);
    }
    return NULL;
}

/*
 * Handles an unfinished DNS request after cancellation or timeout.
 * If already done, joins the worker and frees its request/result here;
 * otherwise marks it abandoned, detaches the worker, and transfers cleanup
 * ownership to that worker. Returns the supplied error code.
 */
static int abandon_dns(dns_request_t *req, pthread_t thread, int error)
{
    pthread_mutex_lock(&req->lock);
    if (req->done) {
        pthread_mutex_unlock(&req->lock);
        pthread_join(thread, NULL);
        freeaddrinfo(req->res);
        pthread_mutex_destroy(&req->lock);
        free(req);
        return error;
    }
    req->abandoned = true;
    pthread_mutex_unlock(&req->lock);
    pthread_detach(thread);
    return error;
}

/*
 * Runs getaddrinfo() on a helper thread so cancellation and the shared
 * deadline can be polled. Joins and returns the result on success; on
 * cancellation/timeout, abandons the worker and returns HTTP_ERR_*.
 */
static int resolve_addresses(const char *host, const char *port, uint64_t deadline,
                             const _Atomic bool *stop, struct addrinfo **res,
                             int *gai_out)
{
    if (stop_requested(stop))
        return HTTP_ERR_CANCELED;
    if (mono_ms() >= deadline)
        return HTTP_ERR_TIMEOUT;

    dns_request_t *req = calloc(1, sizeof(*req));
    if (req == NULL)
        return HTTP_ERR_IO;
    req->host = st_strdup(host);
    req->port = st_strdup(port);
    if (req->host == NULL || req->port == NULL ||
        pthread_mutex_init(&req->lock, NULL) != 0) {
        free(req->host);
        free(req->port);
        free(req);
        return HTTP_ERR_IO;
    }

    pthread_t thread;
    if (pthread_create(&thread, NULL, dns_worker, req) != 0) {
        pthread_mutex_destroy(&req->lock);
        free(req->host);
        free(req->port);
        free(req);
        return HTTP_ERR_IO;
    }

    for (;;) {
        pthread_mutex_lock(&req->lock);
        bool done = req->done;
        pthread_mutex_unlock(&req->lock);
        if (done) {
            pthread_join(thread, NULL);
            *res = req->res;
            *gai_out = req->gai;
            pthread_mutex_destroy(&req->lock);
            free(req);
            return 0;
        }
        if (stop_requested(stop))
            return abandon_dns(req, thread, HTTP_ERR_CANCELED);
        if (mono_ms() >= deadline)
            return abandon_dns(req, thread, HTTP_ERR_TIMEOUT);
        sleep_ms(20);
    }
}

/* Connects one resolved address before the shared deadline. */
static int tcp_connect_addr(const struct addrinfo *ai, uint64_t deadline,
                            const _Atomic bool *stop)
{
    if (stop_requested(stop) || mono_ms() >= deadline)
        return -1;
    int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0)
        return -1;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (set_nonblocking(fd) != 0) {
        close(fd);
        return -1;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    if (connect(fd, ai->ai_addr, ai->ai_addrlen) != 0) {
        if (errno != EINPROGRESS && errno != EINTR) {
            close(fd);
            return -1;
        }
        int w = wait_fd(fd, POLLOUT, 200, stop, deadline);
        if (w != 1) {
            close(fd);
            return -1;
        }
        int soerr = 0;
        socklen_t slen = sizeof(soerr);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) != 0 || soerr != 0) {
            close(fd);
            return -1;
        }
    }
    return fd;
}

/* Resolves, connects and handshakes; 0 on success. */
int http_connect(http_conn_t *c, const url_t *u, int connect_timeout_ms,
                 int io_timeout_ms, const char *ca_file,
                 const _Atomic bool *stop, char *err, size_t errlen)
{
    (void)ca_file; /* the CA bundle is loaded once by tls_init() */
    if (stop_requested(stop)) {
        snprintf(err, errlen, "connection cancelled");
        return HTTP_ERR_CANCELED;
    }
    if (strcmp(u->scheme, "https") == 0 && !tls_available()) {
        snprintf(err, errlen, "TLS support is not compiled in");
        return HTTP_ERR_TLS;
    }

    uint64_t deadline = mono_ms() + (uint64_t)connect_timeout_ms;
    struct addrinfo *res = NULL;
    int gai = 0;
    int rc = resolve_addresses(u->host, u->port, deadline, stop, &res, &gai);
    if (rc == HTTP_ERR_CANCELED) {
        snprintf(err, errlen, "connection cancelled");
        return rc;
    }
    if (rc == HTTP_ERR_TIMEOUT) {
        snprintf(err, errlen, "DNS resolution timed out");
        return rc;
    }
    if (rc != 0) {
        snprintf(err, errlen, "cannot start DNS resolution for %s", u->host);
        return rc;
    }
    if (gai != 0) {
        snprintf(err, errlen, "cannot resolve %s: %s", u->host, gai_strerror(gai));
        return HTTP_ERR_IO;
    }

    int fd = -1;
    for (const struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        fd = tcp_connect_addr(ai, deadline, stop);
        if (fd >= 0)
            break;
        if (stop_requested(stop)) {
            freeaddrinfo(res);
            snprintf(err, errlen, "connection cancelled");
            return HTTP_ERR_CANCELED;
        }
        if (mono_ms() >= deadline)
            break;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        if (stop_requested(stop)) {
            snprintf(err, errlen, "connection cancelled");
            return HTTP_ERR_CANCELED;
        }
        if (mono_ms() >= deadline) {
            snprintf(err, errlen, "connection timed out");
            return HTTP_ERR_TIMEOUT;
        }
        snprintf(err, errlen, "cannot connect to %s:%s", u->host, u->port);
        return HTTP_ERR_IO;
    }

    c->fd = fd;
    c->io_timeout_ms = io_timeout_ms;
    if (strcmp(u->scheme, "https") == 0) {
        char tlserr[256] = "";
        c->tls = tls_connect(fd, u->host, connect_timeout_ms, stop,
                             tlserr, sizeof(tlserr));
        if (c->tls == NULL) {
            snprintf(err, errlen, "%s", tlserr[0] ? tlserr : "TLS handshake failed");
            close(fd);
            c->fd = -1;
            return HTTP_ERR_TLS;
        }
    }
    if (io_timeout_ms > 0) {
        struct timeval tv = {
            .tv_sec = io_timeout_ms / 1000,
            .tv_usec = (io_timeout_ms % 1000) * 1000,
        };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    }
    return 0;
}

/* Reads from the plain socket or TLS connection, draining prebuf first. */
static int conn_read(http_conn_t *c, void *buf, size_t len,
                     const _Atomic bool *stop);
/* Writes to the plain socket or TLS connection with deadline resets. */
static int conn_write(http_conn_t *c, const void *buf, size_t len,
                      const _Atomic bool *stop);

/* Sends the whole buffer, honoring cancellation and timeouts. */
int http_send_all(http_conn_t *c, const void *data, size_t len,
                  const _Atomic bool *stop)
{
    int rc = conn_write(c, data, len, stop);
    if (rc == (int)len)
        return 0;
    return rc < 0 ? rc : HTTP_ERR_IO;
}

/* Formats a request fragment and sends it. */
int http_sendf(http_conn_t *c, const _Atomic bool *stop, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n < 0) {
        va_end(ap);
        return HTTP_ERR_IO;
    }
    char *buf = malloc((size_t)n + 1);
    if (buf == NULL) {
        va_end(ap);
        return HTTP_ERR_IO;
    }
    vsnprintf(buf, (size_t)n + 1, fmt, ap);
    va_end(ap);
    int rc = http_send_all(c, buf, (size_t)n, stop);
    free(buf);
    return rc;
}

static int conn_write(http_conn_t *c, const void *buf, size_t len,
                      const _Atomic bool *stop)
{
    if (c->tls != NULL)
        return tls_write(c->tls, buf, len, c->io_timeout_ms, stop);

    const unsigned char *p = buf;
    size_t off = 0;
    uint64_t deadline = mono_ms() + (uint64_t)c->io_timeout_ms;
    while (off < len) {
        ssize_t n = send(c->fd, p + off, len - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
            deadline = mono_ms() + (uint64_t)c->io_timeout_ms;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int w = wait_fd(c->fd, POLLOUT, 200, stop, deadline);
            if (w == 1)
                continue;
            return w;
        }
        return HTTP_ERR_IO;
    }
    return (int)off;
}

static int conn_read(http_conn_t *c, void *buf, size_t len,
                     const _Atomic bool *stop)
{
    if (c->prebuf_len > 0) {
        size_t take = st_min(c->prebuf_len, len);
        memcpy(buf, c->prebuf, take);
        memmove(c->prebuf, c->prebuf + take, c->prebuf_len - take);
        c->prebuf_len -= take;
        return (int)take;
    }
    if (c->tls != NULL)
        return tls_read(c->tls, buf, len, c->io_timeout_ms, stop);

    uint64_t deadline = mono_ms() + (uint64_t)c->io_timeout_ms;
    for (;;) {
        if (stop_requested(stop))
            return HTTP_ERR_CANCELED;
        ssize_t n = recv(c->fd, buf, len, 0);
        if (n >= 0)
            return (int)n;
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            int w = wait_fd(c->fd, POLLIN, 200, stop, deadline);
            if (w == 1)
                continue;
            return w;
        }
        return HTTP_ERR_IO;
    }
}

/* Finds the CRLFCRLF terminator of the header block. */
static const char *find_header_end(const char *data, size_t len)
{
    if (len < 4)
        return NULL;
    for (size_t i = 0; i + 3 < len; i++) {
        if (data[i] == '\r' && data[i + 1] == '\n' &&
            data[i + 2] == '\r' && data[i + 3] == '\n')
            return data + i;
    }
    return NULL;
}

/* Copies one case-insensitive header value. */
static void header_value(const char *headers, size_t len, const char *name,
                         char *out, size_t outlen)
{
    out[0] = '\0';
    size_t name_len = strlen(name);
    const char *p = headers;
    const char *end = headers + len;
    /* Skip the status line. */
    while (p < end && *p != '\n')
        p++;
    if (p < end)
        p++;
    while (p < end) {
        if (*p == '\r' || *p == '\n')
            break;
        const char *line_end = p;
        while (line_end < end && *line_end != '\n')
            line_end++;
        const char *colon = memchr(p, ':', (size_t)(line_end - p));
        if (colon != NULL && (size_t)(colon - p) == name_len &&
            strncasecmp(p, name, name_len) == 0) {
            const char *v = colon + 1;
            while (v < line_end && (*v == ' ' || *v == '\t'))
                v++;
            size_t n = (size_t)(line_end - v);
            while (n > 0 && (v[n - 1] == '\r' || v[n - 1] == ' ' || v[n - 1] == '\t'))
                n--;
            if (n >= outlen)
                n = outlen - 1;
            memcpy(out, v, n);
            out[n] = '\0';
            return;
        }
        p = line_end;
        if (p < end && *p == '\n')
            p++;
    }
}

/* Reads and parses the status line and headers. */
int http_read_headers(http_conn_t *c, http_response_t *r,
                      const _Atomic bool *stop, char *err, size_t errlen)
{
    r->status = 0;
    r->content_length = -1;
    r->chunked = false;

    sbuf_t head;
    sbuf_init(&head);
    char buf[4096];
    const char *end = NULL;
    while (end == NULL) {
        int n = conn_read(c, buf, sizeof(buf), stop);
        if (n == HTTP_ERR_TIMEOUT) {
            snprintf(err, errlen, "timed out waiting for HTTP response");
            sbuf_free(&head);
            return HTTP_ERR_TIMEOUT;
        }
        if (n == HTTP_ERR_CANCELED) {
            sbuf_free(&head);
            return HTTP_ERR_CANCELED;
        }
        if (n < 0) {
            snprintf(err, errlen, "failed to read HTTP response");
            sbuf_free(&head);
            return HTTP_ERR_IO;
        }
        if (n == 0) {
            snprintf(err, errlen, "connection closed before HTTP headers");
            sbuf_free(&head);
            return HTTP_ERR_PROTOCOL;
        }
        if (!sbuf_append(&head, buf, (size_t)n)) {
            snprintf(err, errlen, "out of memory");
            sbuf_free(&head);
            return HTTP_ERR_IO;
        }
        if (head.len > MAX_HEADER_BYTES) {
            snprintf(err, errlen, "HTTP headers exceed %d bytes", MAX_HEADER_BYTES);
            sbuf_free(&head);
            return HTTP_ERR_PROTOCOL;
        }
        end = find_header_end(head.data, head.len);
    }

    size_t head_len = (size_t)(end - head.data);
    size_t consumed = head_len + 4;
    size_t leftover = head.len - consumed;
    if (leftover > sizeof(c->prebuf)) {
        sbuf_free(&head);
        snprintf(err, errlen, "HTTP body overflows the read buffer");
        return HTTP_ERR_PROTOCOL;
    }
    /* Keep body bytes that arrived with the headers for later reads. */
    if (leftover > 0)
        memcpy(c->prebuf, head.data + consumed, leftover);
    c->prebuf_len = leftover;

    if (!st_has_prefix(head.data, "HTTP/1.")) {
        snprintf(err, errlen, "invalid HTTP status line");
        sbuf_free(&head);
        return HTTP_ERR_PROTOCOL;
    }
    const char *space = memchr(head.data, ' ', head_len);
    if (space == NULL) {
        snprintf(err, errlen, "invalid HTTP status line");
        sbuf_free(&head);
        return HTTP_ERR_PROTOCOL;
    }
    int status = atoi(space + 1);
    if (status < 100 || status > 999) {
        snprintf(err, errlen, "invalid HTTP status code");
        sbuf_free(&head);
        return HTTP_ERR_PROTOCOL;
    }
    r->status = status;

    char value[128];
    header_value(head.data, head_len, "Content-Length", value, sizeof(value));
    if (value[0] != '\0') {
        int64_t v;
        if (st_parse_i64(value, &v) == 0 && v >= 0)
            r->content_length = v;
    }
    /* Chunked wins over Content-Length when both are present. */
    header_value(head.data, head_len, "Transfer-Encoding", value, sizeof(value));
    if (strcasestr(value, "chunked") != NULL)
        r->chunked = true;

    sbuf_free(&head);
    return 0;
}

/* Reads body bytes, including bytes buffered with the headers. */
int http_read_body(http_conn_t *c, void *buf, size_t len,
                   const _Atomic bool *stop)
{
    return conn_read(c, buf, len, stop);
}

/* Reads and discards up to limit body bytes. */
int http_discard(http_conn_t *c, size_t limit, const _Atomic bool *stop)
{
    char buf[8192];
    size_t total = 0;
    while (total < limit) {
        size_t want = st_min(sizeof(buf), limit - total);
        int n = conn_read(c, buf, want, stop);
        if (n == 0)
            break;
        if (n < 0)
            return n;
        total += (size_t)n;
    }
    return (int)total;
}

/* Reads one CRLF-terminated line from the body stream. Returns the line length
 * without the terminator, or a negative error. */
static int chunk_read_line(http_conn_t *c, char *line, size_t cap,
                           const _Atomic bool *stop)
{
    size_t n = 0;
    for (;;) {
        char ch;
        int rc = conn_read(c, &ch, 1, stop);
        if (rc <= 0)
            return rc < 0 ? rc : HTTP_ERR_PROTOCOL;
        if (ch == '\n') {
            if (n > 0 && line[n - 1] == '\r')
                n--;
            line[n] = '\0';
            return (int)n;
        }
        if (n + 1 >= cap)
            return HTTP_ERR_PROTOCOL;
        line[n++] = ch;
    }
}

/* Decodes a chunked response body into out. */
static int read_chunked_body(http_conn_t *c, sbuf_t *out, size_t max_body,
                             const _Atomic bool *stop)
{
    for (;;) {
        char line[128];
        int n = chunk_read_line(c, line, sizeof(line), stop);
        if (n < 0)
            return n;
        char *endp = NULL;
        unsigned long size = strtoul(line, &endp, 16);
        if (endp == line)
            return HTTP_ERR_PROTOCOL;
        while (*endp == ' ' || *endp == '\t')
            endp++;
        if (*endp != '\0' && *endp != ';')
            return HTTP_ERR_PROTOCOL;
        /* A zero chunk is followed by optional trailers and a blank line. */
        if (size == 0) {
            /* Trailers end with an empty line. */
            for (;;) {
                int t = chunk_read_line(c, line, sizeof(line), stop);
                if (t < 0)
                    return t;
                if (t == 0)
                    return 0;
            }
        }
        if (size > max_body || out->len + size > max_body)
            return HTTP_ERR_PROTOCOL;
        size_t left = size;
        while (left > 0) {
            char buf[4096];
            size_t want = st_min(sizeof(buf), left);
            int rc = conn_read(c, buf, want, stop);
            if (rc <= 0)
                return rc < 0 ? rc : HTTP_ERR_PROTOCOL;
            if (!sbuf_append(out, buf, (size_t)rc))
                return HTTP_ERR_IO;
            left -= (size_t)rc;
        }
        if (chunk_read_line(c, line, sizeof(line), stop) != 0)
            return HTTP_ERR_PROTOCOL;
    }
}

/* Reads a fixed-length or EOF-terminated body. */
static int read_plain_body(http_conn_t *c, sbuf_t *out, size_t max_body,
                           long long content_length, const _Atomic bool *stop)
{
    char buf[8192];
    long long left = content_length;
    for (;;) {
        size_t want = sizeof(buf);
        if (left >= 0 && (long long)want > left)
            want = (size_t)left;
        if (left == 0)
            return 0;
        int n = conn_read(c, buf, want, stop);
        if (n == 0)
            return left > 0 ? HTTP_ERR_PROTOCOL : 0;
        if (n < 0)
            return n;
        if (out->len + (size_t)n > max_body)
            return HTTP_ERR_PROTOCOL;
        if (!sbuf_append(out, buf, (size_t)n))
            return HTTP_ERR_IO;
        if (left > 0)
            left -= n;
    }
}

/* Shared request path for the small-body helpers. */
static int http_request(const char *method, const char *raw_url, const char *ua,
                        const char *extra_headers, const char *body,
                        size_t body_len, const char *ca_file, int timeout_ms,
                        size_t max_body, sbuf_t *out, int *status_out,
                        const _Atomic bool *stop, char *err, size_t errlen)
{
    url_t u;
    if (!url_parse(raw_url, &u, err, errlen))
        return HTTP_ERR_PROTOCOL;

    http_conn_t conn;
    http_conn_init(&conn);
    int rc = http_connect(&conn, &u, timeout_ms, timeout_ms, ca_file, stop, err, errlen);
    if (rc != 0) {
        http_conn_close(&conn);
        return rc;
    }

    bool v6 = strchr(u.host, ':') != NULL;
    rc = http_sendf(&conn, stop, "%s %s HTTP/1.1\r\nHost: %s%s%s:%s\r\n"
                    "User-Agent: %s\r\nAccept: */*\r\nConnection: close\r\n",
                    method, u.path, v6 ? "[" : "", u.host, v6 ? "]" : "",
                    u.port, ua != NULL ? ua : "speedtestd/0.1");
    if (rc == 0 && extra_headers != NULL && *extra_headers != '\0')
        rc = http_send_all(&conn, extra_headers, strlen(extra_headers), stop);
    if (rc == 0 && body_len > 0)
        rc = http_send_all(&conn, body, body_len, stop);
    if (rc == 0)
        rc = http_send_all(&conn, "\r\n", 2, stop);
    if (rc != 0) {
        if (rc == HTTP_ERR_TIMEOUT)
            snprintf(err, errlen, "timed out sending HTTP request");
        else if (rc == HTTP_ERR_CANCELED)
            snprintf(err, errlen, "HTTP request cancelled");
        else
            snprintf(err, errlen, "failed to send HTTP request");
        http_conn_close(&conn);
        return rc;
    }

    http_response_t resp;
    rc = http_read_headers(&conn, &resp, stop, err, errlen);
    if (rc != 0) {
        http_conn_close(&conn);
        return rc;
    }
    if (status_out != NULL)
        *status_out = resp.status;
    /* Small-body helpers only accept 2xx. */
    if (resp.status < 200 || resp.status >= 300) {
        snprintf(err, errlen, "server answered HTTP %d", resp.status);
        http_conn_close(&conn);
        return HTTP_ERR_PROTOCOL;
    }
    if (out != NULL) {
        /* Decode chunked bodies; otherwise trust Content-Length. */
        int brc = resp.chunked ? read_chunked_body(&conn, out, max_body, stop)
                               : read_plain_body(&conn, out, max_body,
                                                 resp.content_length, stop);
        if (brc != 0) {
            if (brc == HTTP_ERR_TIMEOUT)
                snprintf(err, errlen, "timed out reading HTTP body");
            else if (brc == HTTP_ERR_CANCELED)
                snprintf(err, errlen, "HTTP request cancelled");
            else if (brc == HTTP_ERR_PROTOCOL)
                snprintf(err, errlen, "invalid or oversized HTTP body");
            else
                snprintf(err, errlen, "failed to read HTTP body");
            http_conn_close(&conn);
            return brc;
        }
    }
    http_conn_close(&conn);
    return 0;
}

/* GET helper that requires a 2xx status and stores the body. */
int http_get(const char *raw_url, const char *ua, const char *extra_headers,
             const char *ca_file, int timeout_ms, size_t max_body,
             sbuf_t *body, int *status_out, const _Atomic bool *stop,
             char *err, size_t errlen)
{
    return http_request("GET", raw_url, ua, extra_headers, NULL, 0, ca_file,
                        timeout_ms, max_body, body, status_out, stop, err, errlen);
}

/* POST helper with an empty body and caller headers. */
int http_post_empty(const char *raw_url, const char *ua, const char *extra_headers,
                    const char *ca_file, int timeout_ms,
                    const _Atomic bool *stop, char *err, size_t errlen)
{
    return http_request("POST", raw_url, ua, extra_headers, "", 0, ca_file,
                        timeout_ms, 4096, NULL, NULL, stop, err, errlen);
}

/* GET / and return the status without reading the body. */
int http_probe(const url_t *u, const char *ua, int timeout_ms, const char *ca_file,
               const _Atomic bool *stop, int *status_out,
               char *err, size_t errlen)
{
    http_conn_t conn;
    http_conn_init(&conn);
    int rc = http_connect(&conn, u, timeout_ms, timeout_ms, ca_file, stop, err, errlen);
    if (rc != 0) {
        http_conn_close(&conn);
        return rc;
    }
    bool v6 = strchr(u->host, ':') != NULL;
    rc = http_sendf(&conn, stop, "GET / HTTP/1.1\r\nHost: %s%s%s:%s\r\n"
                    "User-Agent: %s\r\nAccept: */*\r\nConnection: close\r\n\r\n",
                    v6 ? "[" : "", u->host, v6 ? "]" : "", u->port,
                    ua != NULL ? ua : "speedtestd/0.1");
    http_response_t resp;
    if (rc == 0)
        rc = http_read_headers(&conn, &resp, stop, err, errlen);
    if (rc == 0 && status_out != NULL)
        *status_out = resp.status;
    http_conn_close(&conn);
    return rc;
}