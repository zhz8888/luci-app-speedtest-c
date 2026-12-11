#ifndef SPEEDTEST_CONTROL_H
#define SPEEDTEST_CONTROL_H

/*
 * CAICT control plane: public IP/region lookup and the live node list.
 * Both endpoints are GETs on {base}/dataServer/ and fail over across the
 * dlcv2 and vendor mirror bases.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

/* Maximum number of validated nodes retained from a mobilematch response. */
#define MAX_NODES 1024

typedef struct {
    char outer_ip[64];       /* caller's public IPv4/IPv6 address */
    char region[5][96];      /* country, province, city, district, operator */
    int region_len;          /* entries actually present in region[] */
    char oper_id[32];        /* numeric operator id from the response */
    char oper_name[64];      /* operator display name */
    char city_code[32];      /* CAICT city code */
} ip_loc_t;

typedef struct {
    char host_id[32];        /* CAICT hostid, also used by --server */
    char host_name[320];     /* display name */
    char host_ip[256];       /* literal IP or hostname, without brackets */
    char port[8];            /* decimal port */
    char pname[64];          /* province */
    char city[64];           /* city, falling back to `location` */
    char oper[64];           /* operator, falling back to the loc operator */
} node_t;

typedef struct {
    char base[256];          /* currently working control base, no path */
    char ca_file[512];       /* CA bundle for HTTPS */
    char model[16];          /* "iphone" */
    char pkg[64];            /* com.cnspeedtest.globalspeed */
    char device_id[32];      /* TS-prefixed identity used as `mac` */
} control_t;

void control_init(control_t *c, const char *base, const char *ca_file,
                  const char *device_id);
/* getIpLocSP.php with mirror failover; updates c->base on success. */
int control_resolve(control_t *c, ip_loc_t *loc, const _Atomic bool *stop,
                    char *err, size_t errlen);
/*
 * mobilematch_many.php. Returns a malloc'ed array in *out (caller frees) with
 * invalid hosts/ports removed and hostid/address duplicates collapsed.
 */
int control_match_servers(control_t *c, const ip_loc_t *loc,
                          node_t **out, size_t *count,
                          const _Atomic bool *stop,
                          char *err, size_t errlen);

#endif
