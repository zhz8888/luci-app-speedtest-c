#ifndef SPEEDTEST_TRANSFER_H
#define SPEEDTEST_TRANSFER_H

/*
 * Download/upload measurement windows. Each direction starts a sampler plus N
 * workers, counts bytes with C11 atomics, and writes live progress into the
 * shared state file. Upload additionally adapts request size using request
 * latency and worker count using confirmed throughput and transport backlog.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "caict.h"
#include "state.h"

typedef struct {
    const node_t *node;           /* selected CAICT node */
    const session_t *session;     /* node-issued UUID and timestamp */
    int threads;                  /* worker limit for this direction */
    int duration_ms;              /* measurement window */
    int io_timeout_ms;            /* per-read/write inactivity timeout */
    const char *ca_file;          /* CA bundle (node traffic is plain http) */
    state_t *state;               /* live status written by the sampler */
    const char *state_path;       /* atomic state file path */
    const _Atomic bool *external_stop; /* SIGINT/SIGTERM flag */
} transfer_cfg_t;

typedef struct {
    uint64_t bytes;     /* downloaded bytes or upload payload sent */
    uint64_t confirmed; /* upload payload acknowledged with a 2xx response */
    double bps;         /* final EWMA, bytes per second */
    double max_bps;     /* peak non-overlapping byte-delta rate (>=1 s) */
    int status_code;    /* last HTTP status observed, 0 if none */
    int error_kind;     /* TRANSFER_* */
    char error[192];    /* human-readable failure, safe to log */
} transfer_result_t;

/* Result categories assigned by run_transfer(). measure_candidate() uses
 * cancellation/no-data categories for fallback decisions; main derives the
 * final DONE/FAILED/IDLE state from the return code and stop flag. */
enum {
    TRANSFER_OK = 0,
    TRANSFER_REJECTED, /* HTTP 403 */
    TRANSFER_NO_DATA,  /* window ended with zero counted/confirmed bytes */
    TRANSFER_NETWORK,  /* local setup failure: threads or sampler allocation */
    TRANSFER_CANCELED, /* external stop flag */
    TRANSFER_PROTOCOL, /* unexpected HTTP status with no data */
};

int transfer_download(const transfer_cfg_t *cfg, transfer_result_t *res);
int transfer_upload(const transfer_cfg_t *cfg, transfer_result_t *res);

/* Returns a positive configured count, otherwise online CPUs clamped to 1..8.
 * Callers apply direction-specific caps; upload additionally caps at 16. */
int transfer_worker_limit(int configured);

#endif
