#ifndef SPEEDTEST_TRANSFER_H
#define SPEEDTEST_TRANSFER_H

/*
 * Download/upload measurement windows. Each direction starts a sampler plus N
 * workers, counts bytes with C11 atomics, and writes live progress into the
 * shared state file. Upload additionally adapts request size and worker count
 * to the confirmed throughput.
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
    uint64_t bytes;     /* counted payload bytes */
    uint64_t confirmed; /* upload payload acknowledged with a 2xx response */
    double bps;         /* final EWMA, bytes per second */
    double max_bps;     /* largest 1-second window, bytes per second */
    int status_code;    /* last HTTP status observed, 0 if none */
    int error_kind;     /* TRANSFER_* */
    char error[192];    /* human-readable failure, safe to log */
} transfer_result_t;

/* Result categories; main maps them to the final state phase/error. */
enum {
    TRANSFER_OK = 0,
    TRANSFER_REJECTED, /* HTTP 403 */
    TRANSFER_NO_DATA,  /* window ended with zero counted/confirmed bytes */
    TRANSFER_NETWORK,  /* threads could not start or transport failed */
    TRANSFER_CANCELED, /* external stop flag */
    TRANSFER_PROTOCOL, /* unexpected HTTP status with no data */
};

int transfer_download(const transfer_cfg_t *cfg, transfer_result_t *res);
int transfer_upload(const transfer_cfg_t *cfg, transfer_result_t *res);

/* Auto worker count: CPU cores capped at 8 for download, 16 for upload. */
int transfer_worker_limit(int configured);

#endif
