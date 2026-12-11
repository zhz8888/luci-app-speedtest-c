/* Daemon entry point: signals, instance lock, discovery and phases. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "caict.h"
#include "config.h"
#include "control.h"
#include "http.h"
#include "log.h"
#include "nodes.h"
#include "state.h"
#include "stats.h"
#include "tls.h"
#include "transfer.h"
#include "url.h"
#include "util.h"

/*
 * Measurement pacing and candidate limits. Ten probes at 200 ms mirror the
 * app. Probe up to 20 ranked candidates, then try up to --fallback (default 3)
 * fastest reachable candidates until one delivers data.
 */
#define VERSION "0.1.0"
#define PING_COUNT 10
#define PING_INTERVAL_MS 200
#define PING_TIMEOUT_MS 4000
#define PROBE_TIMEOUT_MS 4000
#define MAX_PROBE_CANDIDATES 20

/* Set by SIGINT/SIGTERM; every network loop polls it. */
static _Atomic bool g_stop;

/* Sets the global stop flag from SIGINT/SIGTERM. */
static void on_signal(int sig)
{
    (void)sig;
    atomic_store_explicit(&g_stop, true, memory_order_relaxed);
}

/* Context for the latency progress callback. */
typedef struct {
    state_t *state;
    const char *path;
} ping_progress_t;

/* Publishes latency progress into the state file. */
static void ping_progress_cb(void *ctx, int done, int total, double ms)
{
    ping_progress_t *p = ctx;
    p->state->progress = total > 0 ? (double)done / (double)total : 0.0;
    if (ms >= 0)
        p->state->ping_ms = ms;
    char err[128];
    if (!state_write(p->path, p->state, err, sizeof(err)))
        log_debug("state write failed: %s", err);
}

/* Writes the state file and logs failures. */
static void write_state_or_log(state_t *state, const char *path)
{
    char err[160];
    if (!state_write(path, state, err, sizeof(err)))
        log_error("cannot write state file: %s", err);
}

/* Marks the current phase as failed and writes the final state. */
static void set_failure(state_t *state, const char *phase, const char *message,
                        const char *path)
{
    char failed[sizeof(state->failed_phase)];
    snprintf(failed, sizeof(failed), "%s", phase != NULL ? phase : "");
    state_set_phase(state, "FAILED");
    snprintf(state->failed_phase, sizeof(state->failed_phase), "%s", failed);
    snprintf(state->error, sizeof(state->error), "%s", message);
    state->current_mbps = 0.0;
    write_state_or_log(state, path);
    log_error("%s failed: %s", failed[0] != '\0' ? failed : "test", message);
}

/* Resets the state to IDLE after a cancelled run. */
static void set_idle(state_t *state, const char *path)
{
    state_set_phase(state, "IDLE");
    state->progress = 0.0;
    state->current_mbps = 0.0;
    state->ping_ms = 0.0;
    state->jitter_ms = 0.0;
    state->download_mbps = 0.0;
    state->upload_mbps = 0.0;
    state->error[0] = '\0';
    state->failed_phase[0] = '\0';
    write_state_or_log(state, path);
}

/* Issues a session, retrying once on dovalid=2. */
static bool session_issue(const node_t *node, const config_t *cfg,
                          const char *device, session_t *session,
                          const _Atomic bool *stop, char *err, size_t errlen)
{
    int rc = caict_issue_session(node, device, cfg->bandwidth, cfg->ca_file,
                                 session, stop, err, errlen);
    if (rc == CAICT_ERR_RETRY) {
        /* The node explicitly asks for one more attempt. */
        uint64_t until = mono_ms() + 500;
        while (mono_ms() < until && !stop_requested(stop))
            sleep_ms(20);
        if (!stop_requested(stop))
            rc = caict_issue_session(node, device, cfg->bandwidth, cfg->ca_file,
                                     session, stop, err, errlen);
    }
    return rc == CAICT_OK;
}

/* Copies sponsor/server labels from the node into state. */
static void pick_node_metadata(state_t *state, const node_t *node)
{
    const char *sponsor = node->oper[0] != '\0' ? node->oper : node->host_name;
    const char *server = node->city[0] != '\0' ? node->city : node->host_name;
    snprintf(state->sponsor, sizeof(state->sponsor), "%.*s",
             (int)(sizeof(state->sponsor) - 1), sponsor);
    snprintf(state->server, sizeof(state->server), "%.*s",
             (int)(sizeof(state->server) - 1), server);
}

/* Resolves the control plane or custom node and ranks candidates. */
static bool build_candidates(const config_t *cfg, control_t *control,
                             node_t **nodes_out, size_t *count_out,
                             node_rank_t *rank, state_t *state,
                             const _Atomic bool *stop,
                             char *err, size_t errlen)
{
    node_t *nodes = NULL;
    size_t count = 0;

    if (cfg->custom_url[0] != '\0') {
        nodes = calloc(1, sizeof(*nodes));
        if (nodes == NULL) {
            snprintf(err, errlen, "out of memory");
            return false;
        }
        if (node_from_url(cfg->custom_url, &nodes[0], err, errlen) != 0) {
            free(nodes);
            return false;
        }
        count = 1;
        rank->items = calloc(1, sizeof(*rank->items));
        if (rank->items == NULL) {
            free(nodes);
            snprintf(err, errlen, "out of memory");
            return false;
        }
        rank->items[0] = &nodes[0];
        rank->count = 1;
        *nodes_out = nodes;
        *count_out = count;
        return true;
    }

    ip_loc_t loc;
    int rc = control_resolve(control, &loc, stop, err, errlen);
    if (rc != 0) {
        if (rc == HTTP_ERR_CANCELED)
            snprintf(err, errlen, "cancelled");
        return false;
    }
    log_info("public IP %s, %s %s %s", loc.outer_ip,
             loc.region_len > 0 ? loc.region[0] : "",
             loc.region_len > 1 ? loc.region[1] : "",
             loc.region_len > 2 ? loc.region[2] : "");
    snprintf(state->ip, sizeof(state->ip), "%s", loc.outer_ip);
    snprintf(state->isp, sizeof(state->isp), "%s", loc.oper_name);
    if (control_match_servers(control, &loc, &nodes, &count, stop, err, errlen) != 0) {
        free(nodes);
        return false;
    }

    if (cfg->server_id[0] != '\0') {
        size_t found = count;
        for (size_t i = 0; i < count; i++) {
            if (strcmp(nodes[i].host_id, cfg->server_id) == 0) {
                found = i;
                break;
            }
        }
        if (found == count) {
            free(nodes);
            snprintf(err, errlen, "server %s not found", cfg->server_id);
            return false;
        }
        rank->items = calloc(1, sizeof(*rank->items));
        if (rank->items == NULL) {
            free(nodes);
            snprintf(err, errlen, "out of memory");
            return false;
        }
        rank->items[0] = &nodes[found];
        rank->count = 1;
    } else {
        if (nodes_rank(nodes, count, cfg->province, cfg->city, cfg->operator,
                       cfg->keyword, MAX_PROBE_CANDIDATES, rank) != 0) {
            free(nodes);
            snprintf(err, errlen, "no servers match the requested filters");
            return false;
        }
    }
    *nodes_out = nodes;
    *count_out = count;
    return true;
}

/* State/path pair shared by the measurement helpers. */
typedef struct {
    state_t *state;
    const char *path;
} run_ctx_t;

/* Measures one candidate. Returns 0 on success, -1 on failure, -2 when the
 * caller should try the next candidate, -3 when cancelled. */
static int measure_candidate(const node_t *node, const run_ctx_t *ctx,
                             const config_t *cfg, const char *device,
                             bool *delivered, char *err, size_t errlen)
{
    const _Atomic bool *stop = &g_stop;
    state_t *state = ctx->state;
    pick_node_metadata(state, node);
    log_info("test server [%s] %s (%s:%s)", node->host_id, node->host_name,
             node->host_ip, node->port);

    state_set_phase(state, "PING");
    state->ping_ms = 0.0;
    state->jitter_ms = 0.0;
    state->progress = 0.0;
    state->current_mbps = 0.0;
    write_state_or_log(state, ctx->path);

    ping_stats_t ping;
    ping_stats_init(&ping);
    ping_progress_t progress = { .state = state, .path = ctx->path };
    int ping_rc = nodes_ping(node, cfg->ping_mode, PING_COUNT, PING_INTERVAL_MS,
                             PING_TIMEOUT_MS, cfg->ca_file, stop, &ping,
                             ping_progress_cb, &progress);
    double avg, min_ms, max_ms, jitter, loss;
    ping_stats_summary(&ping, &avg, &min_ms, &max_ms, &jitter, &loss);
    state->ping_ms = avg;
    state->jitter_ms = jitter;
    state->progress = 1.0;
    write_state_or_log(state, ctx->path);
    log_info("ping avg %.1f ms, min %.1f, max %.1f, jitter %.1f, loss %.0f%%",
             avg, min_ms, max_ms, jitter, loss);
    ping_stats_free(&ping);
    if (ping_rc != 0) {
        if (stop_requested(stop))
            return -3;
        snprintf(err, errlen, "latency probes failed");
        return *delivered ? -1 : -2;
    }

    int download_threads = transfer_worker_limit(cfg->threads);
    int upload_threads = cfg->threads > 0 ? st_min(cfg->threads, 16)
                                          : transfer_worker_limit(0);

    if (!cfg->no_download) {
        state_set_phase(state, "DOWNLOAD");
        state->progress = 0.0;
        state->current_mbps = 0.0;
        write_state_or_log(state, ctx->path);

        session_t session;
        char issue_err[192];
        if (!session_issue(node, cfg, device, &session, stop,
                           issue_err, sizeof(issue_err))) {
            if (stop_requested(stop))
                return -3;
            snprintf(err, errlen, "session: %s", issue_err);
            return *delivered ? -1 : -2;
        }
        transfer_cfg_t tcfg = {
            .node = node,
            .session = &session,
            .threads = download_threads,
            .duration_ms = cfg->duration_s * 1000,
            .io_timeout_ms = 10000,
            .ca_file = cfg->ca_file,
            .state = state,
            .state_path = ctx->path,
            .external_stop = stop,
        };
        transfer_result_t result;
        int rc = transfer_download(&tcfg, &result);
        state->download_mbps = result.bps * 8.0 / 1e6;
        caict_release_session(node, session.key, cfg->ca_file, NULL, 0);
        if (rc != 0) {
            if (result.error_kind == TRANSFER_CANCELED || stop_requested(stop))
                return -3;
            snprintf(err, errlen, "%s", result.error);
            if (result.bytes == 0 && !*delivered)
                return -2;
            return -1;
        }
        *delivered = true;
        state->progress = 1.0;
        write_state_or_log(state, ctx->path);
        log_info("download %.2f Mbps (max %.2f Mbps, %.2f MB)",
                 state->download_mbps, result.max_bps * 8.0 / 1e6,
                 (double)result.bytes / 1e6);
    }

    if (!cfg->no_upload) {
        state_set_phase(state, "UPLOAD");
        state->progress = 0.0;
        state->current_mbps = 0.0;
        write_state_or_log(state, ctx->path);

        session_t session;
        char issue_err[192];
        if (!session_issue(node, cfg, device, &session, stop,
                           issue_err, sizeof(issue_err))) {
            if (stop_requested(stop))
                return -3;
            snprintf(err, errlen, "session: %s", issue_err);
            return -1;
        }
        transfer_cfg_t tcfg = {
            .node = node,
            .session = &session,
            .threads = upload_threads,
            .duration_ms = cfg->duration_s * 1000,
            .io_timeout_ms = 10000,
            .ca_file = cfg->ca_file,
            .state = state,
            .state_path = ctx->path,
            .external_stop = stop,
        };
        transfer_result_t result;
        int rc = transfer_upload(&tcfg, &result);
        state->upload_mbps = result.bps * 8.0 / 1e6;
        caict_release_session(node, session.key, cfg->ca_file, NULL, 0);
        if (rc != 0) {
            if (result.error_kind == TRANSFER_CANCELED || stop_requested(stop))
                return -3;
            snprintf(err, errlen, "%s", result.error);
            return -1;
        }
        *delivered = true;
        state->progress = 1.0;
        write_state_or_log(state, ctx->path);
        log_info("upload %.2f Mbps (confirmed %.2f MB, sent %.2f MB)",
                 state->upload_mbps, (double)result.confirmed / 1e6,
                 (double)result.bytes / 1e6);
    }

    return 0;
}

/* Runs discovery, probing and the per-candidate measurement loop. */
static int run_test(const config_t *cfg, state_t *state, char *err, size_t errlen)
{
    char device[32];
    if (cfg->device_id[0] != '\0') {
        snprintf(device, sizeof(device), "%s", cfg->device_id);
    } else {
        snprintf(device, sizeof(device), "TS");
        rand_hex_upper(device + 2, 16);
    }

    control_t control;
    control_init(&control, cfg->control_url, cfg->ca_file, device);

    node_t *nodes = NULL;
    size_t node_count = 0;
    node_rank_t rank = { 0 };
    /* Resolve the control plane or custom node and rank candidates. */
    if (!build_candidates(cfg, &control, &nodes, &node_count, &rank, state,
                          &g_stop, err, errlen))
        return -1;

    if (rank.count == 0) {
        snprintf(err, errlen, "no servers to test");
        nodes_rank_free(&rank);
        free(nodes);
        return -1;
    }

    state_set_phase(state, "CONNECTING");
    write_state_or_log(state, cfg->state_path);
    /* One probe per candidate, then keep only the fastest fallback set. */
    if (nodes_probe(&rank, cfg->ping_mode, PROBE_TIMEOUT_MS, cfg->ca_file,
                    &g_stop) != 0) {
        if (stop_requested(&g_stop)) {
            snprintf(err, errlen, "cancelled");
            nodes_rank_free(&rank);
            free(nodes);
            return -1;
        }
        snprintf(err, errlen, "no reachable servers");
        nodes_rank_free(&rank);
        free(nodes);
        return -1;
    }
    if (rank.count > (size_t)cfg->fallback)
        rank.count = (size_t)cfg->fallback;

    run_ctx_t ctx = { .state = state, .path = cfg->state_path };
    bool delivered = false;
    int rc = -1;

    /* Try candidates until one delivers data; after that, failures are final. */
    for (size_t i = 0; i < rank.count; i++) {
        if (stop_requested(&g_stop)) {
            snprintf(err, errlen, "cancelled");
            rc = -3;
            break;
        }
        if (i > 0)
            log_info("switching to the next server by latency");
        rc = measure_candidate(rank.items[i], &ctx, cfg, device, &delivered,
                               err, errlen);
        if (rc == 0 || rc == -1 || rc == -3)
            break;
    }
    nodes_rank_free(&rank);
    free(nodes);

    /* Success: publish DONE with the final rates. */
    if (rc == 0) {
        state_set_phase(state, "DONE");
        state->progress = 1.0;
        state->current_mbps = 0.0;
        state->error[0] = '\0';
        state->failed_phase[0] = '\0';
        write_state_or_log(state, cfg->state_path);
        log_info("test complete");
        return 0;
    }
    if (err[0] == '\0')
        snprintf(err, errlen, "speed test failed");
    return -1;
}

/* Parses arguments, takes the instance lock and runs one test. */
int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    config_t cfg;
    config_init(&cfg);
    char err[256] = "";
    int rc = config_parse(&cfg, argc, argv, err, sizeof(err));
    if (rc == CONFIG_HELP || rc == CONFIG_VERSION)
        return 0;
    if (rc != CONFIG_OK) {
        fprintf(stderr, "speedtestd: %s\n", err);
        fprintf(stderr, "Try --help for usage.\n");
        return 2;
    }

    char *dir = path_dirname(cfg.state_path);
    if (dir == NULL || !mkdir_p(dir, 0700)) {
        fprintf(stderr, "speedtestd: cannot create state directory %s: %s\n",
                dir != NULL ? dir : cfg.state_path, strerror(errno));
        free(dir);
        return 1;
    }
    free(dir);

    /* One daemon per state file; a second run exits 3. */
    char lock_path[PATH_MAX];
    int n = snprintf(lock_path, sizeof(lock_path), "%s.lock", cfg.state_path);
    if (n < 0 || (size_t)n >= sizeof(lock_path)) {
        fprintf(stderr, "speedtestd: state lock path is too long\n");
        return 1;
    }
    int lock_fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock_fd < 0) {
        fprintf(stderr, "speedtestd: cannot open state lock %s: %s\n",
                lock_path, strerror(errno));
        return 1;
    }
    if (flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        int lock_err = errno;
        if (lock_err == EWOULDBLOCK || lock_err == EAGAIN)
            fprintf(stderr, "speedtestd: another run is already active\n");
        else
            fprintf(stderr, "speedtestd: cannot acquire state lock: %s\n",
                    strerror(lock_err));
        close(lock_fd);
        return (lock_err == EWOULDBLOCK || lock_err == EAGAIN) ? 3 : 1;
    }
    char pidbuf[32];
    int len = snprintf(pidbuf, sizeof(pidbuf), "%d\n", (int)getpid());
    if (ftruncate(lock_fd, 0) == 0)
        (void)!write(lock_fd, pidbuf, (size_t)len);

    log_init(cfg.log_path, cfg.verbose);
    log_info("speedtestd %s starting (backend=%s, duration=%ds, threads=%d)",
             VERSION, cfg.backend, cfg.duration_s, transfer_worker_limit(cfg.threads));

    /* TLS is only needed when the control plane is used over https. */
    if (cfg.custom_url[0] == '\0' &&
        strncmp(cfg.control_url, "https://", 8) == 0) {
        if (tls_init(cfg.ca_file, err, sizeof(err)) != 0) {
            fprintf(stderr, "speedtestd: %s\n", err);
            log_error("%s", err);
            state_t failed_state;
            state_init(&failed_state, cfg.backend);
            set_failure(&failed_state, "CONNECTING", err, cfg.state_path);
            if (lock_fd >= 0)
                close(lock_fd);
            log_close();
            return 1;
        }
    }

    /* Publish CONNECTING before discovery so the UI leaves IDLE immediately. */
    state_t state;
    state_init(&state, cfg.backend);
    state_set_phase(&state, "CONNECTING");
    write_state_or_log(&state, cfg.state_path);

    /* Run the test and persist DONE, FAILED or IDLE before exiting. */
    err[0] = '\0';
    rc = run_test(&cfg, &state, err, sizeof(err));

    int exit_code;
    if (rc == 0) {
        exit_code = 0;
    } else if (stop_requested(&g_stop)) {
        set_idle(&state, cfg.state_path);
        exit_code = 1;
    } else {
        if (err[0] == '\0')
            snprintf(err, sizeof(err), "speed test failed");
        set_failure(&state, state.phase, err, cfg.state_path);
        exit_code = 1;
    }

    tls_cleanup();
    if (lock_fd >= 0)
        close(lock_fd);
    log_info("speedtestd exiting with code %d", exit_code);
    log_close();
    return exit_code;
}