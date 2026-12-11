#ifndef SPEEDTEST_CAICT_H
#define SPEEDTEST_CAICT_H

/*
 * CAICT node protocol: token derivation, dovalid session issuance and
 * release. A session is per transfer direction; the node-issued UUID
 * authorizes the subsequent download/upload requests.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

#include "control.h"

typedef struct {
    char key[40]; /* issued UUID, 36 characters */
    char ts[24];  /* issuance timestamp, reused as download r= */
} session_t;

/* Result of caict_issue_session(); the caller decides whether to retry or
 * move to the next candidate node. */
enum {
    CAICT_OK = 0,
    CAICT_ERR_BUSY = 1,     /* dovalid 0 */
    CAICT_ERR_RETRY = 2,    /* dovalid 2 */
    CAICT_ERR_REJECTED = 3, /* dovalid -1 */
    CAICT_ERR_INVALID = 4,  /* malformed response */
    CAICT_ERR_NETWORK = 5,  /* transport or non-2xx HTTP status */
    CAICT_ERR_CANCELED = 6, /* stop flag */
};

/*
 * token = md5( md5("model="+model+"&imei="+id)
 *            + md5("stime="+ts+"&band="+bw+"&rand=12345555") )
 * `out` receives 32 lowercase hex digits plus NUL.
 */
void caict_compute_token(const char *model, const char *device_id,
                         const char *unix_ts, int bandwidth, char out[33]);
/* Builds http://host:port (brackets IPv6 literals). */
void caict_node_base(const node_t *node, char *out, size_t outlen);
/*
 * GET /speed/dovalid with an empty key. On success fills out->key/out->ts.
 * A `2` response is returned as CAICT_ERR_RETRY; session_issue() retries once.
 */
int caict_issue_session(const node_t *node, const char *device_id, int bandwidth,
                        const char *ca_file, session_t *out,
                        const _Atomic bool *stop, char *err, size_t errlen);
/*
 * Best-effort POST /speed/dovalid?key=...; transport/HTTP failures are logged,
 * while cancellation returns silently. timeout_ms <= 0 selects a 3 s timeout.
 * Pass stop == NULL to allow release after cancellation.
 */
void caict_release_session(const node_t *node, const char *uuid,
                           const char *ca_file, const _Atomic bool *stop,
                           int timeout_ms);

#endif
