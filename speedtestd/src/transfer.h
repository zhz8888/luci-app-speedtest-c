#ifndef SPEEDTEST_TRANSFER_H
#define SPEEDTEST_TRANSFER_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "caict.h"
#include "state.h"

typedef struct {
    const node_t *node;
    const session_t *session;
    int threads;
    int duration_ms;
    int io_timeout_ms;
    const char *ca_file;
    state_t *state;
    const char *state_path;
    const _Atomic bool *external_stop;
} transfer_cfg_t;

typedef struct {
    uint64_t bytes;     /* counted payload bytes */
    uint64_t confirmed; /* upload payload acknowledged with a 2xx response */
    double bps;         /* final EWMA, bytes per second */
    double max_bps;     /* largest 1-second window, bytes per second */
    int status_code;
    int error_kind;
    char error[192];
} transfer_result_t;

enum {
    TRANSFER_OK = 0,
    TRANSFER_REJECTED,
    TRANSFER_NO_DATA,
    TRANSFER_NETWORK,
    TRANSFER_CANCELED,
    TRANSFER_PROTOCOL,
};

int transfer_download(const transfer_cfg_t *cfg, transfer_result_t *res);
int transfer_upload(const transfer_cfg_t *cfg, transfer_result_t *res);

/* Auto worker count: CPU cores capped at 8. */
int transfer_worker_limit(int configured);

#endif