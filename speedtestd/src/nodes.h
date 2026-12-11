#ifndef SPEEDTEST_NODES_H
#define SPEEDTEST_NODES_H

/*
 * Node filtering/ranking and latency probing. Ranking mirrors the Go client
 * (city 4, operator 2, province 1) so the same region wins in both versions.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

#include "control.h"
#include "stats.h"

/* Ranked view over the node array owned by control_match_servers(). */
typedef struct {
    const node_t **items;
    size_t count;
} node_rank_t;

/* Called after completed latency attempts; ms is -1 on failure.
 * Cancellation may end the loop without a final callback. */
typedef void (*ping_cb_t)(void *ctx, int done, int total, double ms);

void nodes_rank_free(node_rank_t *r);

/* Filters by province/city/operator/keyword, ranks by the same weights as the
 * Go client (city 4, operator 2, province 1), and keeps at most max_keep. */
int nodes_rank(const node_t *nodes, size_t count,
               const char *province, const char *city, const char *oper,
               const char *keyword, int max_keep, node_rank_t *out);

/* Probes each candidate once (HTTP GET / or a TCP handshake), drops failures
 * and sorts the rest by latency. */
int nodes_probe(node_rank_t *rank, const char *ping_mode, int timeout_ms,
                const char *ca_file, const _Atomic bool *stop);

/* Sequential latency probes for the measurement phase. */
int nodes_ping(const node_t *node, const char *ping_mode, int count,
               int interval_ms, int timeout_ms, const char *ca_file,
               const _Atomic bool *stop, ping_stats_t *stats,
               ping_cb_t cb, void *ctx);

/* Builds a node from host:port or an http:// URL (custom-url mode). */
int node_from_url(const char *raw, node_t *node, char *err, size_t errlen);

#endif
