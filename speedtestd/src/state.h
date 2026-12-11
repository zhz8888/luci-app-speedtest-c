#ifndef SPEEDTEST_STATE_H
#define SPEEDTEST_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int schema;
    int pid;
    char phase[16];
    char backend[24];
    int64_t started_at;
    int64_t updated_at;
    char isp[96];
    char ip[64];
    char sponsor[128];
    char server[128];
    double ping_ms;
    double jitter_ms;
    double download_mbps;
    double upload_mbps;
    double current_mbps;
    double progress;
    char error[192];
    char failed_phase[16];
} state_t;

void state_init(state_t *st, const char *backend);
void state_set_phase(state_t *st, const char *phase);
bool state_write(const char *path, state_t *st, char *err, size_t errlen);

#endif