#ifndef SPEEDTEST_STATE_H
#define SPEEDTEST_STATE_H

/*
 * In-memory view of /tmp/speedtest/state.json. The C daemon writes on phase
 * transitions, and the transfer sampler publishes progress about every 250 ms.
 * rpcd may atomically rewrite a stale busy state to FAILED; LuCI reads it.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int schema;              /* state format version, currently 1 */
    int pid;                 /* daemon pid, used by the ucode liveness check */
    char phase[16];          /* IDLE/CONNECTING/PING/DOWNLOAD/UPLOAD/DONE/FAILED */
    char backend[24];        /* "global" */
    int64_t started_at;      /* Unix seconds */
    int64_t updated_at;      /* Unix seconds, refreshed on every write */
    char isp[96];            /* operator display name */
    char ip[64];             /* public IP */
    char sponsor[128];       /* node operator */
    char server[128];        /* node city/name */
    double ping_ms;          /* mean RTT, -1 when all probes failed */
    double jitter_ms;        /* mean absolute successive RTT difference */
    double download_mbps;    /* final download result, 0 until measured */
    double upload_mbps;      /* final confirmed upload result */
    double current_mbps;     /* live EWMA during a transfer */
    double progress;         /* 0..1 within the current phase */
    char error[192];         /* empty means JSON null */
    char failed_phase[16];   /* phase that failed, empty means JSON null */
} state_t;

void state_init(state_t *st, const char *backend);
void state_set_phase(state_t *st, const char *phase);
/* Serializes and atomically replaces `path`; updates updated_at. */
bool state_write(const char *path, state_t *st, char *err, size_t errlen);

#endif
