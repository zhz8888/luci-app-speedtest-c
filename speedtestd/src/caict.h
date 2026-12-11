#ifndef SPEEDTEST_CAICT_H
#define SPEEDTEST_CAICT_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

#include "control.h"

typedef struct {
    char key[40]; /* issued UUID */
    char ts[24];  /* issuance timestamp, reused as download r= */
} session_t;

enum {
    CAICT_OK = 0,
    CAICT_ERR_BUSY = 1,
    CAICT_ERR_RETRY = 2,
    CAICT_ERR_REJECTED = 3,
    CAICT_ERR_INVALID = 4,
    CAICT_ERR_NETWORK = 5,
    CAICT_ERR_CANCELED = 6,
};

void caict_compute_token(const char *model, const char *device_id,
                         const char *unix_ts, int bandwidth, char out[33]);
void caict_node_base(const node_t *node, char *out, size_t outlen);
int caict_issue_session(const node_t *node, const char *device_id, int bandwidth,
                        const char *ca_file, session_t *out,
                        const _Atomic bool *stop, char *err, size_t errlen);
void caict_release_session(const node_t *node, const char *uuid,
                           const char *ca_file, const _Atomic bool *stop,
                           int timeout_ms);

#endif