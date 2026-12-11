/* CAICT node protocol: token, dovalid session and release. */
#include "caict.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "http.h"
#include "log.h"
#include "md5.h"
#include "url.h"
#include "util.h"

/* dovalid identity and timeouts; the token salt is fixed by the app. */
#define IE_UA "Mozilla/5.0 (Windows NT 6.1; Trident/7.0; rv:11.0) like Gecko"
#define TOKEN_SALT "12345555"
#define ISSUE_TIMEOUT_MS 15000
#define RELEASE_TIMEOUT_MS 3000

/* Computes the dovalid token from the model, device and timestamp. */
void caict_compute_token(const char *model, const char *device_id,
                         const char *unix_ts, int bandwidth, char out[33])
{
    char buf[256];
    char h1[33], h2[33];

    snprintf(buf, sizeof(buf), "model=%s&imei=%s", model, device_id);
    /* h1 binds the model and device id. */
    md5_hex(buf, strlen(buf), h1);
    snprintf(buf, sizeof(buf), "stime=%s&band=%d&rand=%s",
             unix_ts, bandwidth, TOKEN_SALT);
    /* h2 binds the timestamp, bandwidth and fixed salt. */
    md5_hex(buf, strlen(buf), h2);

    char both[80];
    snprintf(both, sizeof(both), "%s%s", h1, h2);
    /* The request token is md5(h1 + h2). */
    md5_hex(both, strlen(both), out);
}

/* Builds the node base URL, bracketing IPv6 literals. */
void caict_node_base(const node_t *node, char *out, size_t outlen)
{
    bool v6 = strchr(node->host_ip, ':') != NULL;
    snprintf(out, outlen, "http://%s%s%s:%s",
             v6 ? "[" : "", node->host_ip, v6 ? "]" : "", node->port);
}

/* Validates the canonical 8-4-4-4-12 UUID form. */
static bool is_uuid(const char *s)
{
    if (strlen(s) != 36)
        return false;
    for (int i = 0; i < 36; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (s[i] != '-')
                return false;
        } else if (!isxdigit((unsigned char)s[i])) {
            return false;
        }
    }
    return true;
}

/* Issues a node session and maps dovalid responses. */
int caict_issue_session(const node_t *node, const char *device_id, int bandwidth,
                        const char *ca_file, session_t *out,
                        const _Atomic bool *stop, char *err, size_t errlen)
{
    memset(out, 0, sizeof(*out));
    char ts[24];
    snprintf(ts, sizeof(ts), "%lld", (long long)unix_seconds());
    char token[33];
    caict_compute_token("iphone", device_id, ts, bandwidth, token);

    char base[320];
    caict_node_base(node, base, sizeof(base));
    sbuf_t url, query;
    sbuf_init(&url);
    sbuf_init(&query);
    bool ok = sbuf_appendf(&url, "%s/speed/dovalid?", base);
    /* key is empty on issuance, like the app. */
    sbuf_append_str(&query, "key=&flag=true&bandwidth=");
    sbuf_appendf(&query, "%d", bandwidth);
    sbuf_append_str(&query, "&model=iphone&imei=");
    url_encode_append(&query, device_id);
    sbuf_append_str(&query, "&time=");
    url_encode_append(&query, ts);
    sbuf_append_str(&query, "&token=");
    url_encode_append(&query, token);
    sbuf_append_str(&query, "&pkg=");
    url_encode_append(&query, "com.cnspeedtest.globalspeed");
    ok = ok && sbuf_append(&url, query.data, query.len);
    sbuf_free(&query);
    if (!ok) {
        sbuf_free(&url);
        snprintf(err, errlen, "out of memory");
        return CAICT_ERR_INVALID;
    }

    sbuf_t body;
    sbuf_init(&body);
    int status = 0;
    log_debug("dovalid request to %s (%zu bytes)", base, url.len);
    int rc = http_get(url.data, IE_UA, NULL, ca_file, ISSUE_TIMEOUT_MS,
                      4096, &body, &status, stop, err, errlen);
    sbuf_free(&url);
    if (rc == HTTP_ERR_CANCELED) {
        sbuf_free(&body);
        return CAICT_ERR_CANCELED;
    }
    if (rc != 0) {
        if (status != 0)
            snprintf(err, errlen, "session request answered HTTP %d", status);
        sbuf_free(&body);
        return CAICT_ERR_NETWORK;
    }
    if (body.len > 4096) {
        sbuf_free(&body);
        snprintf(err, errlen, "node response exceeds 4 KiB");
        return CAICT_ERR_INVALID;
    }
    char answer[4097];
    memcpy(answer, body.data != NULL ? body.data : "", body.len);
    answer[body.len] = '\0';
    sbuf_free(&body);
    st_trim(answer);

    /* Only a complete 1-{UUID} answer authorizes a session. */
    if (strncmp(answer, "1-", 2) == 0 && is_uuid(answer + 2)) {
        memcpy(out->key, answer + 2, 36);
        out->key[36] = '\0';
        snprintf(out->ts, sizeof(out->ts), "%.*s",
                 (int)(sizeof(out->ts) - 1), ts);
        return CAICT_OK;
    }
    /* Map the node's short status codes to caller decisions. */
    if (strcmp(answer, "0") == 0 || strcmp(answer, "0-") == 0) {
        snprintf(err, errlen, "node busy");
        return CAICT_ERR_BUSY;
    }
    if (strcmp(answer, "2") == 0 || strcmp(answer, "2-") == 0) {
        snprintf(err, errlen, "node asked to retry");
        return CAICT_ERR_RETRY;
    }
    if (strcmp(answer, "-1") == 0 || strcmp(answer, "-1-") == 0) {
        snprintf(err, errlen, "node rejected the session");
        return CAICT_ERR_REJECTED;
    }
    snprintf(err, errlen, "invalid dovalid response");
    return CAICT_ERR_INVALID;
}

/* Best-effort POST that ends the node session. */
void caict_release_session(const node_t *node, const char *uuid,
                           const char *ca_file, const _Atomic bool *stop,
                           int timeout_ms)
{
    if (uuid == NULL || *uuid == '\0')
        return;
    char base[320];
    caict_node_base(node, base, sizeof(base));
    sbuf_t url;
    sbuf_init(&url);
    sbuf_appendf(&url, "%s/speed/dovalid?key=", base);
    url_encode_append(&url, uuid);

    char err[160];
    int rc = http_post_empty(url.data, IE_UA,
                             "Content-Type: application/x-www-form-urlencoded\r\n"
                             "Content-Length: 0\r\n",
                             ca_file, timeout_ms > 0 ? timeout_ms : RELEASE_TIMEOUT_MS,
                             stop, err, sizeof(err));
    sbuf_free(&url);
    if (rc == HTTP_ERR_CANCELED)
        return;
    if (rc != 0) {
        /* Session release is best effort; the node expires it on its own. */
        log_debug("session release failed: %s", err);
    }
}