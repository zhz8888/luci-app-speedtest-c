/* CAICT control plane: IP location and live node discovery. */
#include "control.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http.h"
#include "json.h"
#include "log.h"
#include "url.h"
#include "util.h"

/* Control requests are bounded in time and size. */
#define CONTROL_TIMEOUT_MS 15000
#define CONTROL_MAX_BODY   (4u << 20)
#define CONTROL_UA \
    "Mozilla/5.0 (Windows NT 6.1; Trident/7.0; rv:11.0) like Gecko"

/* Vendor mirrors tried after the configured base; the working one is sticky. */
static const char *const MIRRORS[] = {
    "https://dlc.duoweisoft.com:8096",
    "http://dlcv2.duoweisoft.com:8088",
};

/* Fills the control-plane identity and CA defaults. */
void control_init(control_t *c, const char *base, const char *ca_file,
                  const char *device_id)
{
    memset(c, 0, sizeof(*c));
    snprintf(c->base, sizeof(c->base), "%s", base);
    snprintf(c->ca_file, sizeof(c->ca_file), "%s", ca_file);
    snprintf(c->model, sizeof(c->model), "iphone");
    snprintf(c->pkg, sizeof(c->pkg), "com.cnspeedtest.globalspeed");
    snprintf(c->device_id, sizeof(c->device_id), "%s", device_id);
}

/* Builds one control URL and performs a bounded GET. */
static int control_get(const char *base, const char *path, const char *query,
                       const char *ca_file, sbuf_t *body,
                       const _Atomic bool *stop, char *err, size_t errlen)
{
    char url[2048];
    int n = snprintf(url, sizeof(url), "%s%s%s", base, path,
                     query != NULL && *query != '\0' ? query : "");
    if (n < 0 || (size_t)n >= sizeof(url)) {
        snprintf(err, errlen, "control URL too long");
        return HTTP_ERR_PROTOCOL;
    }
    return http_get(url, CONTROL_UA, NULL, ca_file, CONTROL_TIMEOUT_MS,
                    CONTROL_MAX_BODY, body, NULL, stop, err, errlen);
}

/* Tries the pinned base first, then the vendor mirrors. The working base is
 * stored for the rest of the run. */
static int control_get_failover(control_t *c, const char *path,
                                const char *query, sbuf_t *body,
                                const _Atomic bool *stop,
                                char *err, size_t errlen)
{
    char last_err[256] = "";
    int last_rc = HTTP_ERR_IO;
    for (int attempt = -1; attempt < (int)(sizeof(MIRRORS) / sizeof(MIRRORS[0]));
         attempt++) {
        const char *base = attempt < 0 ? c->base : MIRRORS[attempt];
        if (attempt >= 0 && strcmp(base, c->base) == 0)
            continue;
        sbuf_reset(body);
        last_err[0] = '\0';
        int rc = control_get(base, path, query, c->ca_file, body, stop,
                             last_err, sizeof(last_err));
        if (rc == 0) {
            if (attempt >= 0) {
                log_info("control plane switched to %s", base);
                snprintf(c->base, sizeof(c->base), "%s", MIRRORS[attempt]);
            }
            return 0;
        }
        last_rc = rc;
        if (rc == HTTP_ERR_CANCELED)
            break;
        log_debug("control base %s failed: %s", base, last_err);
    }
    snprintf(err, errlen, "%s",
             last_err[0] != '\0' ? last_err : "control plane unreachable");
    return last_rc == HTTP_ERR_CANCELED ? HTTP_ERR_CANCELED : HTTP_ERR_IO;
}

/* Appends one URL-encoded query parameter. */
static void query_append(sbuf_t *q, const char *key, const char *value, bool first)
{
    if (!first)
        sbuf_append_char(q, '&');
    url_encode_append(q, key);
    sbuf_append_char(q, '=');
    url_encode_append(q, value != NULL ? value : "");
}

/* Parses the pipe-delimited getIpLocSP response. */
static int parse_ip_loc(const char *body, ip_loc_t *loc, char *err, size_t errlen)
{
    char *copy = st_strdup(body);
    if (copy == NULL) {
        snprintf(err, errlen, "out of memory");
        return -1;
    }
    st_trim(copy);
    memset(loc, 0, sizeof(*loc));

    char *parts[6] = { 0 };
    int count = 0;
    char *save = NULL;
    for (char *tok = strtok_r(copy, "|", &save); tok != NULL && count < 6;
         tok = strtok_r(NULL, "|", &save)) {
        parts[count++] = tok;
    }
    if (count < 4 || parts[0][0] == '\0') {
        snprintf(err, errlen, "unexpected getIpLocSP response");
        free(copy);
        return -1;
    }
    snprintf(loc->outer_ip, sizeof(loc->outer_ip), "%s", parts[0]);
    st_trim(loc->outer_ip);
    snprintf(loc->oper_id, sizeof(loc->oper_id), "%s", parts[2]);
    st_trim(loc->oper_id);
    snprintf(loc->oper_name, sizeof(loc->oper_name), "%s", parts[3]);
    st_trim(loc->oper_name);
    if (count >= 5) {
        snprintf(loc->city_code, sizeof(loc->city_code), "%s", parts[4]);
        st_trim(loc->city_code);
    }

    /* Region is a JSON array; fall back to the raw string on parse errors. */
    json_value *region = json_parse(parts[1], strlen(parts[1]));
    if (region != NULL && json_type_of(region) == JSON_ARRAY) {
        size_t n = json_array_len(region);
        if (n > 5)
            n = 5;
        for (size_t i = 0; i < n; i++) {
            const char *s = json_string(json_array_get(region, i));
            if (s != NULL)
                snprintf(loc->region[i], sizeof(loc->region[i]), "%s", s);
        }
        loc->region_len = (int)n;
        json_free(region);
    } else {
        json_free(region);
        snprintf(loc->region[0], sizeof(loc->region[0]), "%s", parts[1]);
        loc->region_len = 1;
    }
    free(copy);
    return 0;
}

/* Resolves the caller IP/region with mirror failover. */
int control_resolve(control_t *c, ip_loc_t *loc, const _Atomic bool *stop,
                    char *err, size_t errlen)
{
    sbuf_t query, body;
    sbuf_init(&query);
    sbuf_init(&body);
    sbuf_append_str(&query, "?tag=ios&mac=");
    url_encode_append(&query, c->device_id);

    int rc = control_get_failover(c, "/dataServer/getIpLocSP.php", query.data,
                                  &body, stop, err, errlen);
    sbuf_free(&query);
    if (rc == 0)
        rc = parse_ip_loc(body.data != NULL ? body.data : "", loc, err, errlen);
    sbuf_free(&body);
    return rc;
}

/* Copies a node JSON field as text. */
static void node_text(const json_value *obj, const char *key,
                      char *out, size_t outlen)
{
    out[0] = '\0';
    json_field_text(obj, key, out, outlen);
}

/* Reports whether a hostid or address is already present. */
static bool node_seen(node_t *nodes, size_t count, const node_t *candidate)
{
    char addr[320];
    snprintf(addr, sizeof(addr), "%s:%s", candidate->host_ip, candidate->port);
    for (size_t i = 0; i < count; i++) {
        if (strcmp(nodes[i].host_id, candidate->host_id) == 0)
            return true;
        char other[320];
        snprintf(other, sizeof(other), "%s:%s", nodes[i].host_ip, nodes[i].port);
        if (strcmp(addr, other) == 0)
            return true;
    }
    return false;
}

/* Trims brackets and validates a node host. */
static int filter_host(char *host)
{
    st_trim(host);
    size_t n = strlen(host);
    if (n >= 2 && host[0] == '[' && host[n - 1] == ']') {
        memmove(host, host + 1, n - 2);
        host[n - 2] = '\0';
    }
    return url_valid_host(host) ? 0 : -1;
}

/* Fetches, validates and deduplicates the live node list. */
int control_match_servers(control_t *c, const ip_loc_t *loc,
                          node_t **out, size_t *count,
                          const _Atomic bool *stop,
                          char *err, size_t errlen)
{
    *out = NULL;
    *count = 0;

    const char *province = loc->region_len >= 3 ? loc->region[1] : "";
    const char *city = loc->region_len >= 3 ? loc->region[2] : "";
    const char *oper = loc->oper_name;
    bool ipv6 = strchr(loc->outer_ip, ':') != NULL;

    sbuf_t query, body;
    sbuf_init(&query);
    sbuf_init(&body);
    /* Query mirrors the app's mobilematch parameters. */
    sbuf_append_char(&query, '?');
    query_append(&query, "ip", loc->outer_ip, true);
    query_append(&query, "network", "4", false);
    query_append(&query, "province", province, false);
    query_append(&query, "city", city, false);
    query_append(&query, "wifioper", oper, false);
    query_append(&query, "mobileoperid", "", false);
    query_append(&query, "ipv6", ipv6 ? "1" : "0", false);
    query_append(&query, "model", c->model, false);
    query_append(&query, "pkg", c->pkg, false);

    int rc = control_get_failover(c, "/dataServer/mobilematch_many.php",
                                  query.data, &body, stop, err, errlen);
    sbuf_free(&query);
    log_debug("mobilematch body %zu bytes: %.60s", body.len,
              body.data != NULL ? body.data : "");
    if (rc != 0) {
        sbuf_free(&body);
        return rc;
    }

    /* Reject malformed JSON and non-array responses outright. */
    json_value *root = json_parse(body.data != NULL ? body.data : "",
                                  body.len);
    sbuf_free(&body);
    if (root == NULL || json_type_of(root) != JSON_ARRAY) {
        json_free(root);
        snprintf(err, errlen, "invalid mobilematch response");
        return HTTP_ERR_PROTOCOL;
    }

    size_t n = json_array_len(root);
    size_t cap = n < 64 ? 64 : (n > MAX_NODES ? MAX_NODES : n);
    node_t *nodes = calloc(cap, sizeof(*nodes));
    if (nodes == NULL) {
        json_free(root);
        snprintf(err, errlen, "out of memory");
        return -1;
    }
    size_t kept = 0;
    for (size_t i = 0; i < n && kept < cap; i++) {
        const json_value *item = json_array_get(root, i);
        if (item == NULL || json_type_of(item) != JSON_OBJECT)
            continue;
        node_t node;
        memset(&node, 0, sizeof(node));
        node_text(item, "hostid", node.host_id, sizeof(node.host_id));
        node_text(item, "hostname", node.host_name, sizeof(node.host_name));
        node_text(item, "hostip", node.host_ip, sizeof(node.host_ip));
        node_text(item, "port", node.port, sizeof(node.port));
        node_text(item, "pname", node.pname, sizeof(node.pname));
        node_text(item, "city", node.city, sizeof(node.city));
        if (node.city[0] == '\0')
            node_text(item, "location", node.city, sizeof(node.city));
        node_text(item, "oper", node.oper, sizeof(node.oper));
        if (node.oper[0] == '\0')
            snprintf(node.oper, sizeof(node.oper), "%s", oper);

        /* Drop incomplete or invalid nodes before ranking. */
        if (node.host_id[0] == '\0' || node.host_name[0] == '\0')
            continue;
        if (filter_host(node.host_ip) != 0 || !url_valid_port(node.port))
            continue;
        if (node_seen(nodes, kept, &node))
            continue;
        nodes[kept++] = node;
    }
    json_free(root);
    if (kept == 0) {
        free(nodes);
        snprintf(err, errlen, "control plane returned no usable nodes");
        return HTTP_ERR_PROTOCOL;
    }
    *out = nodes;
    *count = kept;
    return 0;
}