#ifndef SPEEDTEST_CONFIG_H
#define SPEEDTEST_CONFIG_H

/*
 * Command-line configuration and validation. The procd init script reads UCI
 * and passes these values as arguments; the daemon itself never parses UCI.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

/* config_parse() result codes; HELP/VERSION are not errors. */
#define CONFIG_OK       0
#define CONFIG_ERROR    2
#define CONFIG_HELP     10
#define CONFIG_VERSION  11

typedef struct {
    char backend[24];      /* only "global" is implemented */
    char state_path[512];  /* /tmp/speedtest/state.json */
    char log_path[512];    /* empty logs to stderr */
    char control_url[256]; /* normalized scheme://host:port */
    char ca_file[512];     /* CA bundle for https */
    char device_id[32];    /* empty means generate a fresh TS id */
    char province[64];     /* optional node filters */
    char city[64];
    char operator[64];
    char keyword[64];
    char server_id[32];    /* optional hostid */
    char custom_url[512];  /* skip the control plane */
    char ping_mode[8];     /* "http" or "tcp" */
    int duration_s;        /* per-direction window, 1..120 */
    int threads;           /* 0 = auto */
    int bandwidth;         /* dovalid hint, Mbps */
    int fallback;          /* candidate nodes tried by latency */
    bool no_download;
    bool no_upload;
    bool verbose;
} config_t;

void config_init(config_t *cfg);
/* Returns CONFIG_OK, CONFIG_ERROR, CONFIG_HELP or CONFIG_VERSION. */
int config_parse(config_t *cfg, int argc, char **argv,
                 char *err, size_t errlen);
void config_usage(FILE *out, const char *prog);

#endif
