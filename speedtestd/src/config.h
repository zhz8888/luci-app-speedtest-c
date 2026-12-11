#ifndef SPEEDTEST_CONFIG_H
#define SPEEDTEST_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#define CONFIG_OK       0
#define CONFIG_ERROR    2
#define CONFIG_HELP     10
#define CONFIG_VERSION  11

typedef struct {
    char backend[24];
    char state_path[512];
    char log_path[512];
    char control_url[256];
    char ca_file[512];
    char device_id[32];
    char province[64];
    char city[64];
    char operator[64];
    char keyword[64];
    char server_id[32];
    char custom_url[512];
    char ping_mode[8];
    int duration_s;
    int threads;
    int bandwidth;
    int fallback;
    bool no_download;
    bool no_upload;
    bool verbose;
} config_t;

void config_init(config_t *cfg);
int config_parse(config_t *cfg, int argc, char **argv,
                 char *err, size_t errlen);
void config_usage(FILE *out, const char *prog);

#endif