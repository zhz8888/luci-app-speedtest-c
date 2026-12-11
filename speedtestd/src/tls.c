/*
 * TLS transport for the control plane. With HAVE_MBEDTLS the connection is a
 * verified mbedTLS client (CA chain + SNI/hostname); the fallback branch keeps
 * the rest of the daemon linkable for http-only deployments.
 */
#include "tls.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "util.h"

#ifdef HAVE_MBEDTLS

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

/* One verified client connection; the socket fd stays owned by http_conn_t. */
typedef struct {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    int fd;
} tls_conn_t;

/* Process-wide mbedTLS state, initialized once by tls_init(). */
static mbedtls_entropy_context g_entropy;
static mbedtls_ctr_drbg_context g_ctr_drbg;
static mbedtls_x509_crt g_cacert;
static bool g_initialized;

/* Reports whether this build includes mbedTLS. */
bool tls_available(void)
{
    return true;
}

/* Formats an mbedTLS error with its human-readable detail. */
static int fail(char *err, size_t errlen, const char *what, int code)
{
    char detail[160] = "";
    if (code != 0)
        mbedtls_strerror(code, detail, sizeof(detail));
    snprintf(err, errlen, "%s%s%s", what, code != 0 ? ": " : "", detail);
    return -1;
}

/* Initializes entropy, CTR-DRBG and the CA bundle once. */
int tls_init(const char *ca_file, char *err, size_t errlen)
{
    if (g_initialized)
        return 0;
    mbedtls_entropy_init(&g_entropy);
    mbedtls_ctr_drbg_init(&g_ctr_drbg);
    mbedtls_x509_crt_init(&g_cacert);

    int ret = mbedtls_ctr_drbg_seed(&g_ctr_drbg, mbedtls_entropy_func, &g_entropy,
                                    (const unsigned char *)"speedtestd", 10);
    if (ret != 0) {
        tls_cleanup();
        return fail(err, errlen, "TLS RNG init failed", ret);
    }
    ret = mbedtls_x509_crt_parse_file(&g_cacert, ca_file);
    if (ret != 0) {
        tls_cleanup();
        char detail[160] = "";
        mbedtls_strerror(ret, detail, sizeof(detail));
        snprintf(err, errlen, "cannot load CA bundle %s: %s", ca_file, detail);
        return -1;
    }
    g_initialized = true;
    return 0;
}

/* Frees the global mbedTLS contexts; safe on a zeroed state. */
void tls_cleanup(void)
{
    mbedtls_x509_crt_free(&g_cacert);
    mbedtls_ctr_drbg_free(&g_ctr_drbg);
    mbedtls_entropy_free(&g_entropy);
    g_initialized = false;
}

/* Polls in short slices so the stop flag is checked while waiting. */
static int wait_fd(int fd, short events, int slice_ms, const _Atomic bool *stop)
{
    struct pollfd pfd = { .fd = fd, .events = events };
    int rc = poll(&pfd, 1, slice_ms);
    if (rc < 0 && errno == EINTR)
        return 0;
    if (rc < 0)
        return -1;
    if (stop_requested(stop))
        return -3;
    if (rc == 0)
        return 0;
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
        /* Let the TLS layer read the final bytes / error. */
        return 1;
    }
    return 1;
}

/* mbedTLS BIO callback; EAGAIN maps to WANT_WRITE so the caller polls. */
static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    int fd = *(int *)ctx;
    ssize_t n = send(fd, buf, len, MSG_NOSIGNAL);
    if (n >= 0)
        return (int)n;
    if (errno == EAGAIN || errno == EWOULDBLOCK)
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    if (errno == EINTR)
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    return MBEDTLS_ERR_NET_SEND_FAILED;
}

/* mbedTLS BIO callback; EAGAIN maps to WANT_READ so the caller polls. */
static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    int fd = *(int *)ctx;
    ssize_t n = recv(fd, buf, len, 0);
    if (n >= 0)
        return (int)n;
    if (errno == EAGAIN || errno == EWOULDBLOCK)
        return MBEDTLS_ERR_SSL_WANT_READ;
    if (errno == EINTR)
        return MBEDTLS_ERR_SSL_WANT_READ;
    return MBEDTLS_ERR_NET_RECV_FAILED;
}

/* Builds a verified client, performs the handshake and checks the peer. */
void *tls_connect(int fd, const char *host, int timeout_ms,
                  const _Atomic bool *stop, char *err, size_t errlen)
{
    if (!g_initialized) {
        snprintf(err, errlen, "TLS is not initialized");
        return NULL;
    }
    tls_conn_t *c = calloc(1, sizeof(*c));
    if (c == NULL) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    c->fd = fd;
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);

    int ret = mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                          MBEDTLS_SSL_TRANSPORT_STREAM,
                                          MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0)
        goto tls_fail;
    /* Never downgrade to VERIFY_NONE: the control plane carries session data. */
    mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &g_ctr_drbg);
    mbedtls_ssl_conf_ca_chain(&c->conf, &g_cacert, NULL);
    ret = mbedtls_ssl_setup(&c->ssl, &c->conf);
    if (ret != 0)
        goto tls_fail;
    ret = mbedtls_ssl_set_hostname(&c->ssl, host);
    if (ret != 0)
        goto tls_fail;
    mbedtls_ssl_set_bio(&c->ssl, &c->fd, bio_send, bio_recv, NULL);

    /* Non-blocking handshake: WANT_* means poll and retry until the deadline. */
    uint64_t deadline = mono_ms() + (uint64_t)timeout_ms;
    for (;;) {
        if (stop_requested(stop)) {
            snprintf(err, errlen, "TLS handshake cancelled");
            goto tls_fail_quiet;
        }
        ret = mbedtls_ssl_handshake(&c->ssl);
        if (ret == 0)
            break;
        if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (mono_ms() >= deadline) {
                snprintf(err, errlen, "TLS handshake timed out");
                goto tls_fail_quiet;
            }
            int w = wait_fd(fd, ret == MBEDTLS_ERR_SSL_WANT_READ ? POLLIN : POLLOUT,
                            200, stop);
            if (w == -3) {
                snprintf(err, errlen, "TLS handshake cancelled");
                goto tls_fail_quiet;
            }
            continue;
        }
        goto tls_fail;
    }

    /* VERIFY_REQUIRED already fails the handshake; keep the explicit check. */
    uint32_t flags = mbedtls_ssl_get_verify_result(&c->ssl);
    if (flags != 0) {
        char detail[200] = "";
        mbedtls_x509_crt_verify_info(detail, sizeof(detail), "", flags);
        snprintf(err, errlen, "certificate verification failed:%s", detail);
        goto tls_fail_quiet;
    }
    return c;

tls_fail:
    fail(err, errlen, "TLS handshake failed", ret);
tls_fail_quiet:
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->conf);
    free(c);
    return NULL;
}

/* Reads with an inactivity deadline; progress resets the timer. */
int tls_read(void *conn, void *buf, size_t len, int timeout_ms,
             const _Atomic bool *stop)
{
    tls_conn_t *c = conn;
    uint64_t deadline = mono_ms() + (uint64_t)timeout_ms;
    for (;;) {
        if (stop_requested(stop))
            return -3;
        int ret = mbedtls_ssl_read(&c->ssl, buf, len);
        if (ret > 0) {
            deadline = mono_ms() + (uint64_t)timeout_ms;
            return ret;
        }
        if (ret == 0 || ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
            return 0;
        if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (mono_ms() >= deadline)
                return -2;
            int w = wait_fd(c->fd, ret == MBEDTLS_ERR_SSL_WANT_READ ? POLLIN : POLLOUT,
                            200, stop);
            if (w == -3)
                return -3;
            if (w < 0)
                return -1;
            continue;
        }
        return -1;
    }
}

/* Writes the whole buffer with the same deadline/cancel semantics as reads. */
int tls_write(void *conn, const void *buf, size_t len, int timeout_ms,
              const _Atomic bool *stop)
{
    tls_conn_t *c = conn;
    const unsigned char *p = buf;
    size_t off = 0;
    uint64_t deadline = mono_ms() + (uint64_t)timeout_ms;
    while (off < len) {
        if (stop_requested(stop))
            return -3;
        int ret = mbedtls_ssl_write(&c->ssl, p + off, len - off);
        if (ret > 0) {
            off += (size_t)ret;
            deadline = mono_ms() + (uint64_t)timeout_ms;
            continue;
        }
        if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (mono_ms() >= deadline)
                return -2;
            int w = wait_fd(c->fd, ret == MBEDTLS_ERR_SSL_WANT_READ ? POLLIN : POLLOUT,
                            200, stop);
            if (w == -3)
                return -3;
            if (w < 0)
                return -1;
            continue;
        }
        return -1;
    }
    return (int)off;
}

/* Sends close_notify (best effort) and frees the TLS context, not the fd. */
void tls_close(void *conn)
{
    tls_conn_t *c = conn;
    if (c == NULL)
        return;
    mbedtls_ssl_close_notify(&c->ssl);
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->conf);
    free(c);
}

#else /* !HAVE_MBEDTLS */

/*
 * Non-TLS build: every entry point fails with a clear error so an http-only
 * deployment still links. The stubs intentionally ignore their arguments.
 */

/* No TLS backend in this build. */
bool tls_available(void)
{
    return false;
}

/* Reports that TLS was not compiled in. */
int tls_init(const char *ca_file, char *err, size_t errlen)
{
    (void)ca_file;
    snprintf(err, errlen, "TLS support is not compiled in");
    return -1;
}

/* Nothing to release. */
void tls_cleanup(void)
{
}

/* Always fails with a clear message. */
void *tls_connect(int fd, const char *host, int timeout_ms,
                  const _Atomic bool *stop, char *err, size_t errlen)
{
    (void)fd;
    (void)host;
    (void)timeout_ms;
    (void)stop;
    snprintf(err, errlen, "TLS support is not compiled in");
    return NULL;
}

/* Always reports an error. */
int tls_read(void *conn, void *buf, size_t len, int timeout_ms,
             const _Atomic bool *stop)
{
    (void)conn;
    (void)buf;
    (void)len;
    (void)timeout_ms;
    (void)stop;
    return -1;
}

/* Always reports an error. */
int tls_write(void *conn, const void *buf, size_t len, int timeout_ms,
              const _Atomic bool *stop)
{
    (void)conn;
    (void)buf;
    (void)len;
    (void)timeout_ms;
    (void)stop;
    return -1;
}

/* Nothing to close. */
void tls_close(void *conn)
{
    (void)conn;
}

#endif