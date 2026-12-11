#ifndef SPEEDTEST_CONTROL_H
#define SPEEDTEST_CONTROL_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

#define MAX_NODES 1024

typedef struct {
    char outer_ip[64];
    char region[5][96];
    int region_len;
    char oper_id[32];
    char oper_name[64];
    char city_code[32];
} ip_loc_t;

typedef struct {
    char host_id[32];
    char host_name[320];
    char host_ip[256];
    char port[8];
    char pname[64];
    char city[64];
    char oper[64];
} node_t;

typedef struct {
    char base[256];
    char ca_file[512];
    char model[16];
    char pkg[64];
    char device_id[32];
} control_t;

void control_init(control_t *c, const char *base, const char *ca_file,
                  const char *device_id);
int control_resolve(control_t *c, ip_loc_t *loc, const _Atomic bool *stop,
                    char *err, size_t errlen);
int control_match_servers(control_t *c, const ip_loc_t *loc,
                          node_t **out, size_t *count,
                          const _Atomic bool *stop,
                          char *err, size_t errlen);

#endif