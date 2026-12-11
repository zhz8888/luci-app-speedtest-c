/* Node filtering, ranking and latency probing. */
#define _GNU_SOURCE
#include "nodes.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http.h"
#include "log.h"
#include "url.h"
#include "util.h"

/* Bounded parallelism for the one-shot candidate probes. */
#define PROBE_THREADS 8

/* Releases the ranked pointer array. */
void nodes_rank_free(node_rank_t *r)
{
    free(r->items);
    r->items = NULL;
    r->count = 0;
}

/* Case-insensitive substring test. */
static bool contains_ci(const char *haystack, const char *needle)
{
    if (needle == NULL || *needle == '\0')
        return true;
    char *h = st_strdup(haystack != NULL ? haystack : "");
    char *n = st_strdup(needle);
    if (h == NULL || n == NULL) {
        free(h);
        free(n);
        return false;
    }
    for (char *p = h; *p != '\0'; p++)
        *p = (char)tolower((unsigned char)*p);
    for (char *p = n; *p != '\0'; p++)
        *p = (char)tolower((unsigned char)*p);
    bool found = strstr(h, n) != NULL;
    free(h);
    free(n);
    return found;
}

/* Scores a node by province, operator and city matches. */
static int node_score(const node_t *n, const char *province, const char *city,
                      const char *oper)
{
    int score = 0;
    if (province != NULL && *province != '\0' && strstr(n->pname, province) != NULL)
        score += 1;
    if (oper != NULL && *oper != '\0' && strstr(n->oper, oper) != NULL)
        score += 2;
    if (city != NULL && *city != '\0' && contains_ci(n->city, city))
        score += 4;
    return score;
}

/* Applies the province/city/operator/keyword filters. */
static bool node_matches(const node_t *n, const char *province, const char *city,
                         const char *oper, const char *keyword)
{
    if (oper != NULL && *oper != '\0' && strstr(n->oper, oper) == NULL)
        return false;
    if (province != NULL && *province != '\0' && strstr(n->pname, province) == NULL)
        return false;
    if (city != NULL && *city != '\0' && !contains_ci(n->city, city) &&
        !contains_ci(n->host_name, city))
        return false;
    if (keyword != NULL && *keyword != '\0') {
        if (!contains_ci(n->host_id, keyword) && !contains_ci(n->host_name, keyword) &&
            !contains_ci(n->pname, keyword) && !contains_ci(n->city, keyword) &&
            !contains_ci(n->oper, keyword) && !contains_ci(n->host_ip, keyword))
            return false;
    }
    return true;
}

/* Sort key: score first, original index for stable ordering. */
typedef struct {
    int score;
    size_t index;
} scored_t;

/* Sorts by score descending, then by original index. */
static int scored_cmp(const void *a, const void *b)
{
    const scored_t *x = a, *y = b;
    if (x->score != y->score)
        return x->score > y->score ? -1 : 1;
    return x->index < y->index ? -1 : (x->index > y->index ? 1 : 0);
}

/* Filters, scores and truncates the candidate list. */
int nodes_rank(const node_t *nodes, size_t count,
               const char *province, const char *city, const char *oper,
               const char *keyword, int max_keep, node_rank_t *out)
{
    out->items = NULL;
    out->count = 0;
    if (count == 0)
        return -1;

    /* Score matches, then sort and truncate to the probe limit. */
    scored_t *scored = calloc(count, sizeof(*scored));
    if (scored == NULL)
        return -1;
    size_t kept = 0;
    for (size_t i = 0; i < count; i++) {
        if (!node_matches(&nodes[i], province, city, oper, keyword))
            continue;
        scored[kept].score = node_score(&nodes[i], province, city, oper);
        scored[kept].index = i;
        kept++;
    }
    if (kept == 0) {
        free(scored);
        return -1;
    }
    qsort(scored, kept, sizeof(*scored), scored_cmp);
    if (max_keep > 0 && kept > (size_t)max_keep)
        kept = (size_t)max_keep;

    out->items = calloc(kept, sizeof(*out->items));
    if (out->items == NULL) {
        free(scored);
        return -1;
    }
    for (size_t i = 0; i < kept; i++)
        out->items[i] = &nodes[scored[i].index];
    out->count = kept;
    free(scored);
    return 0;
}

/* Builds an http://host:port/ URL for a probe. */
static void node_url(const node_t *node, url_t *u)
{
    memset(u, 0, sizeof(*u));
    snprintf(u->scheme, sizeof(u->scheme), "http");
    snprintf(u->host, sizeof(u->host), "%s", node->host_ip);
    snprintf(u->port, sizeof(u->port), "%s", node->port);
    snprintf(u->path, sizeof(u->path), "/");
}

/* Shared queue and latency slots for the probe workers. */
typedef struct {
    node_rank_t *rank;
    double *latency;
    const char *ping_mode;
    int timeout_ms;
    const char *ca_file;
    const _Atomic bool *stop;
    _Atomic size_t next;
} probe_ctx_t;

/* Drains the candidate queue and records one latency per node. */
static void *probe_worker(void *arg)
{
    probe_ctx_t *ctx = arg;
    for (;;) {
        size_t i = atomic_fetch_add_explicit(&ctx->next, 1, memory_order_relaxed);
        if (i >= ctx->rank->count || stop_requested(ctx->stop))
            break;
        const node_t *node = ctx->rank->items[i];
        url_t u;
        node_url(node, &u);
        uint64_t start = mono_ms();
        int status = 0;
        char err[160];
        int rc;
        if (strcmp(ctx->ping_mode, "tcp") == 0) {
            http_conn_t conn;
            http_conn_init(&conn);
            rc = http_connect(&conn, &u, ctx->timeout_ms, ctx->timeout_ms,
                              ctx->ca_file, ctx->stop, err, sizeof(err));
            http_conn_close(&conn);
        } else {
            rc = http_probe(&u, "speedtestd/0.1", ctx->timeout_ms,
                            ctx->ca_file, ctx->stop, &status, err, sizeof(err));
        }
        /* Accept any HTTP status below 500, including 404. */
        if (rc == 0 && (strcmp(ctx->ping_mode, "tcp") == 0 || status < 500))
            ctx->latency[i] = (double)(mono_ms() - start);
        else
            ctx->latency[i] = -1.0;
        log_debug("probe %s:%s -> %.1f ms", node->host_ip, node->port,
                  ctx->latency[i]);
    }
    return NULL;
}

/* Probes candidates in parallel, drops failures and sorts by RTT. */
int nodes_probe(node_rank_t *rank, const char *ping_mode, int timeout_ms,
                const char *ca_file, const _Atomic bool *stop)
{
    if (rank->count == 0)
        return -1;
    probe_ctx_t ctx = {
        .rank = rank,
        .ping_mode = ping_mode,
        .timeout_ms = timeout_ms,
        .ca_file = ca_file,
        .stop = stop,
    };
    ctx.latency = malloc(rank->count * sizeof(*ctx.latency));
    if (ctx.latency == NULL)
        return -1;
    atomic_init(&ctx.next, 0);

    /* Probe in parallel; the atomic index drains the queue. */
    size_t threads = rank->count < PROBE_THREADS ? rank->count : PROBE_THREADS;
    pthread_t tids[PROBE_THREADS];
    size_t started = 0;
    for (size_t i = 0; i < threads; i++) {
        if (pthread_create(&tids[started], NULL, probe_worker, &ctx) == 0)
            started++;
    }
    for (size_t i = 0; i < started; i++)
        pthread_join(tids[i], NULL);
    /* If thread creation failed, finish the queue on this thread. */
    probe_worker(&ctx);

    const node_t **live = calloc(rank->count, sizeof(*live));
    double *order = calloc(rank->count, sizeof(*order));
    if (live == NULL || order == NULL) {
        free(live);
        free(order);
        free(ctx.latency);
        return -1;
    }
    size_t n = 0;
    for (size_t i = 0; i < rank->count; i++) {
        if (ctx.latency[i] < 0)
            continue;
        live[n] = rank->items[i];
        order[n] = ctx.latency[i];
        n++;
    }
    /* Insertion sort keeps equal RTTs in their original order. */
    for (size_t i = 1; i < n; i++) {
        const node_t *item = live[i];
        double lat = order[i];
        size_t j = i;
        while (j > 0 && order[j - 1] > lat) {
            live[j] = live[j - 1];
            order[j] = order[j - 1];
            j--;
        }
        live[j] = item;
        order[j] = lat;
    }
    free(rank->items);
    rank->items = live;
    rank->count = n;
    free(order);
    free(ctx.latency);
    return n > 0 ? 0 : -1;
}

/* Runs the sequential latency probes for the measurement phase. */
int nodes_ping(const node_t *node, const char *ping_mode, int count,
               int interval_ms, int timeout_ms, const char *ca_file,
               const _Atomic bool *stop, ping_stats_t *stats,
               ping_cb_t cb, void *ctx)
{
    url_t u;
    node_url(node, &u);
    for (int i = 0; i < count; i++) {
        if (stop_requested(stop))
            break;
        uint64_t start = mono_ms();
        int status = 0;
        char err[160];
        int rc;
        if (strcmp(ping_mode, "tcp") == 0) {
            http_conn_t conn;
            http_conn_init(&conn);
            rc = http_connect(&conn, &u, timeout_ms, timeout_ms, ca_file, stop,
                              err, sizeof(err));
            http_conn_close(&conn);
        } else {
            rc = http_probe(&u, "speedtestd/0.1", timeout_ms, ca_file, stop,
                            &status, err, sizeof(err));
        }
        double ms = (double)(mono_ms() - start);
        /* HTTP probes accept any status below 500, including 404. */
        if (rc == 0 && (strcmp(ping_mode, "tcp") == 0 || status < 500)) {
            ping_stats_add(stats, ms);
            if (cb != NULL)
                cb(ctx, i + 1, count, ms);
        } else if (rc == HTTP_ERR_CANCELED) {
            break;
        } else {
            ping_stats_fail(stats);
            if (cb != NULL)
                cb(ctx, i + 1, count, -1.0);
            log_debug("ping %d to %s:%s failed: %s", i + 1, node->host_ip,
                      node->port, err);
        }
        if (i + 1 < count && interval_ms > 0) {
            uint64_t until = mono_ms() + (uint64_t)interval_ms;
            while (mono_ms() < until && !stop_requested(stop))
                sleep_ms(10);
        }
    }
    return stats->count > 0 ? 0 : -1;
}

/* Builds a custom node from host:port or an http URL. */
int node_from_url(const char *raw, node_t *node, char *err, size_t errlen)
{
    memset(node, 0, sizeof(*node));
    url_t u;
    if (!url_parse(raw, &u, err, errlen))
        return -1;
    if (strcmp(u.scheme, "http") != 0) {
        snprintf(err, errlen, "custom node URL must use http");
        return -1;
    }
    snprintf(node->host_id, sizeof(node->host_id), "Custom");
    snprintf(node->host_ip, sizeof(node->host_ip), "%s", u.host);
    snprintf(node->port, sizeof(node->port), "%s", u.port);
    bool v6 = strchr(u.host, ':') != NULL;
    snprintf(node->host_name, sizeof(node->host_name), "%s%s%s:%s",
             v6 ? "[" : "", u.host, v6 ? "]" : "", u.port);
    snprintf(node->pname, sizeof(node->pname), "custom");
    snprintf(node->city, sizeof(node->city), "custom");
    snprintf(node->oper, sizeof(node->oper), "custom");
    return 0;
}