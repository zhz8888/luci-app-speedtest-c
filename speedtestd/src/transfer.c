/* Download/upload windows with adaptive upload concurrency. */
#define _GNU_SOURCE
#include "transfer.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "http.h"
#include "log.h"
#include "nodes.h"
#include "stats.h"
#include "url.h"
#include "util.h"

/*
 * Protocol constants. The user agents and multipart boundary are the exact
 * strings the CAICT app sends; upload sizes follow the 500 ms / 2 s rule.
 */
#define DOWNLOAD_UA \
    "Mozilla/5.0 (Windows NT 10.0; WOW64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/100.0.4896.60 Safari/537.36"
#define UPLOAD_UA "Dalvik/1.6.0 (Linux; U; Android 4.2.2; GT-I9505 Build/JDQ39)"
#define UPLOAD_BOUNDARY "00content0boundary00"
#define UPLOAD_MIN (4u << 10)
#define UPLOAD_MAX (4u << 20)
#define UPLOAD_CHUNK (64u << 10)
#define CONNECT_TIMEOUT_MS 8000
#define IO_TIMEOUT_MS 10000
#define SAMPLE_INTERVAL_MS 50
#define STATE_INTERVAL_TICKS 5 /* 250 ms */
#define PEAK_INTERVAL_MS 1000

/*
 * Shared measurement state. Workers only mutate the atomics; the sampler
 * thread owns the EWMA/peak fields and is the only writer of the state file
 * while a phase is running.
 */
typedef struct {
    _Atomic uint64_t total;        /* downloaded bytes or upload payload sent */
    _Atomic uint64_t confirmed;    /* upload payload acknowledged with 2xx */
    _Atomic uint64_t payload_sent; /* upload payload handed to send() */
    _Atomic uint64_t sample;       /* cumulative counted bytes; currently unused */
    _Atomic int status;            /* last HTTP status observed */
    _Atomic int active_workers;    /* upload workers currently enabled */
    _Atomic int max_workers;       /* configured upload worker cap */
    _Atomic uint64_t request_size; /* payload size for the next upload */
    _Atomic bool stop;             /* phase shutdown */
    _Atomic bool fatal;            /* 403: stop early and report rejection */
    _Atomic bool stable;           /* sampler saw a stable window */
    uint64_t max_bps;              /* peak non-overlapping byte-delta rate (>=1 s) */
    double ewma_bps;               /* final EWMA, bytes/sec */
    uint64_t started_ms;           /* monotonic phase start */
    int duration_ms;               /* configured window */
    bool upload;                   /* direction selector */
    state_t *state;                /* live status object */
    const char *state_path;        /* state file path */
    welford_t welford;             /* 5 s moving window */
    uint64_t adapt_confirmed;      /* confirmed bytes at the last adapt tick */
    uint64_t adapt_ms;             /* last adapt tick */
    double best_rate;              /* best confirmed rate seen */
} transfer_t;

/* Per-worker context; all workers share the phase deadline. */
typedef struct {
    transfer_t *t;
    const transfer_cfg_t *cfg;
    int id;
    uint64_t deadline_ms;
} worker_arg_t;

/* Returns the configured worker count or the CPU cap. */
int transfer_worker_limit(int configured)
{
    if (configured > 0)
        return configured;
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    if (cpus < 1)
        cpus = 1;
    if (cpus > 8)
        cpus = 8;
    return (int)cpus;
}

/* Builds the node URL used for connections. */
static void make_node_url(const node_t *node, url_t *u)
{
    memset(u, 0, sizeof(*u));
    snprintf(u->scheme, sizeof(u->scheme), "http");
    snprintf(u->host, sizeof(u->host), "%s", node->host_ip);
    snprintf(u->port, sizeof(u->port), "%s", node->port);
    snprintf(u->path, sizeof(u->path), "/");
}

/* Formats the Host header, bracketing IPv6 literals. */
static void make_host_header(const node_t *node, char *out, size_t outlen)
{
    bool v6 = strchr(node->host_ip, ':') != NULL;
    snprintf(out, outlen, "%s%s%s:%s", v6 ? "[" : "", node->host_ip,
             v6 ? "]" : "", node->port);
}

/* Grows or shrinks the next upload payload by request time. */
static void observe_upload_request(transfer_t *t, uint64_t size, uint64_t took_ms)
{
    if (took_ms < 500) {
        /* Fast request: grow the next payload for all workers via CAS. */
        uint64_t cur = atomic_load_explicit(&t->request_size, memory_order_relaxed);
        uint64_t next = size * 2;
        if (next > UPLOAD_MAX)
            next = UPLOAD_MAX;
        if (next > cur) {
            atomic_compare_exchange_strong_explicit(&t->request_size, &cur, next,
                                                    memory_order_relaxed,
                                                    memory_order_relaxed);
        }
    } else if (took_ms > 2000) {
        /* Slow request: shrink only, never below 4 KiB. */
        uint64_t next = size / 2;
        if (next < UPLOAD_MIN)
            next = UPLOAD_MIN;
        for (;;) {
            uint64_t cur = atomic_load_explicit(&t->request_size, memory_order_relaxed);
            if (cur <= next)
                break;
            if (atomic_compare_exchange_weak_explicit(&t->request_size, &cur, next,
                                                      memory_order_relaxed,
                                                      memory_order_relaxed))
                break;
        }
    }
}

/* Adjusts the active upload workers from the confirmed rate. */
static void adapt_upload_workers(transfer_t *t, uint64_t now)
{
    if (now - t->adapt_ms < 1000)
        return;
    uint64_t elapsed_ms = now - t->adapt_ms;
    if (elapsed_ms == 0)
        return;
    uint64_t confirmed = atomic_load_explicit(&t->confirmed, memory_order_relaxed);
    uint64_t delta = confirmed - t->adapt_confirmed;
    t->adapt_confirmed = confirmed;
    t->adapt_ms = now;
    if (delta == 0)
        return;

    double rate = (double)delta * 1000.0 / (double)elapsed_ms;
    int active = atomic_load_explicit(&t->active_workers, memory_order_relaxed);
    int max = atomic_load_explicit(&t->max_workers, memory_order_relaxed);
    uint64_t sent = atomic_load_explicit(&t->payload_sent, memory_order_relaxed);
    uint64_t backlog = sent > confirmed ? sent - confirmed : 0;

    if (t->best_rate == 0.0 || rate > t->best_rate * 1.05) {
        /* Throughput improved: add one worker until the cap. */
        t->best_rate = rate;
        if (active < max) {
            active++;
            atomic_store_explicit(&t->active_workers, active, memory_order_relaxed);
            log_debug("upload workers: %d/%d, %.2f MB/s", active, max,
                      rate / 1e6);
        }
        return;
    }
    if (active > 1 && (rate < t->best_rate * 0.85 ||
                       backlog > (uint64_t)active * 2 * 1024 * 1024)) {
        /* Rate dropped or the transport is backlogged: reduce the pool. */
        double factor = 1.0;
        if (t->best_rate > 0 && rate < t->best_rate * 0.85)
            factor = st_min(factor, rate / t->best_rate);
        uint64_t limit = (uint64_t)active * 2 * 1024 * 1024;
        if (backlog > limit)
            factor = st_min(factor, (double)limit / (double)backlog);
        int target;
        if (factor >= 1.0) {
            target = active - 1;
        } else {
            target = (int)ceil((double)active * factor);
            if (target >= active)
                target = active - 1;
        }
        if (target < 1)
            target = 1;
        atomic_store_explicit(&t->active_workers, target, memory_order_relaxed);
        t->best_rate = rate;
        log_debug("upload workers: %d/%d, %.2f MB/s, backlog %.2f MB", target,
                  max, rate / 1e6, (double)backlog / 1e6);
    }
}

/* Samples rates, writes state and computes the EWMA. */
static void *sampler_worker(void *arg)
{
    transfer_t *t = arg;
    uint64_t start = t->started_ms;
    uint64_t prev_ms = start;
    uint64_t prev_total = 0;
    uint64_t peak_ms = start;
    uint64_t peak_total = 0;
    int ticks = 0;

    for (;;) {
        if (atomic_load_explicit(&t->stop, memory_order_relaxed))
            break;
        uint64_t now = mono_ms();
        if (now - start >= (uint64_t)t->duration_ms)
            break;
        sleep_ms(SAMPLE_INTERVAL_MS);
        if (atomic_load_explicit(&t->stop, memory_order_relaxed))
            break;
        if (atomic_load_explicit(&t->fatal, memory_order_relaxed))
            break;
        now = mono_ms();
        uint64_t total = atomic_load_explicit(
            t->upload ? &t->confirmed : &t->total, memory_order_relaxed);
        double elapsed_s = (double)(now - start) / 1000.0;
        double dt_s = (double)(now - prev_ms) / 1000.0;
        if (dt_s <= 0)
            continue;
        double instant = (double)(total - prev_total) / dt_s;
        double global = elapsed_s > 0 ? (double)total / elapsed_s : 0.0;
        double value = t->upload ? global : instant;
        /* Feed the 5 s window; a stable result ends the phase early. */
        bool stable = welford_update(&t->welford, global, value);
        t->ewma_bps = welford_ewma(&t->welford);
        if (t->state != NULL) {
            t->state->current_mbps = t->ewma_bps * 8.0 / 1e6;
            t->state->progress = elapsed_s * 1000.0 / (double)t->duration_ms;
            if (t->state->progress > 1.0)
                t->state->progress = 1.0;
        }
        prev_ms = now;
        prev_total = total;
        if (stable)
            atomic_store_explicit(&t->stable, true, memory_order_relaxed);

        /* Publish live progress every 250 ms. */
        if (++ticks % STATE_INTERVAL_TICKS == 0 && t->state != NULL &&
            t->state_path != NULL) {
            char err[128];
            if (!state_write(t->state_path, t->state, err, sizeof(err)))
                log_debug("state write failed: %s", err);
        }
        /* Track the largest non-overlapping byte-delta rate for the result. */
        if (now - peak_ms >= PEAK_INTERVAL_MS) {
            double pdt = (double)(now - peak_ms) / 1000.0;
            double bps = (double)(total - peak_total) / pdt;
            if (bps > (double)t->max_bps)
                t->max_bps = (uint64_t)bps;
            peak_ms = now;
            peak_total = total;
        }
        if (t->upload)
            adapt_upload_workers(t, now);
    }

    if (t->state != NULL && t->state_path != NULL) {
        char err[128];
        if (!state_write(t->state_path, t->state, err, sizeof(err)))
            log_debug("state write failed: %s", err);
    }
    return NULL;
}

/* Loops GET requests and counts body bytes until the window ends. */
static void *download_worker(void *arg)
{
    worker_arg_t *w = arg;
    transfer_t *t = w->t;
    const transfer_cfg_t *cfg = w->cfg;
    const node_t *node = cfg->node;
    char host_header[320];
    make_host_header(node, host_header, sizeof(host_header));
    url_t u;
    make_node_url(node, &u);

    char path[256];
    snprintf(path, sizeof(path), "/speed/File(1G).dl?r=%s&key=%s",
             cfg->session->ts, cfg->session->key);

    while (!stop_requested(&t->stop) && !stop_requested(&t->fatal) &&
           mono_ms() < w->deadline_ms) {
        http_conn_t conn;
        http_conn_init(&conn);
        char err[192];
        int rc = http_connect(&conn, &u, CONNECT_TIMEOUT_MS, IO_TIMEOUT_MS,
                              cfg->ca_file, &t->stop, err, sizeof(err));
        if (rc != 0) {
            http_conn_close(&conn);
            if (rc == HTTP_ERR_CANCELED)
                break;
            sleep_ms(50);
            continue;
        }
        rc = http_sendf(&conn, &t->stop,
                        "GET %s HTTP/1.1\r\n"
                        "Accept: */*\r\n"
                        "Connection: close\r\n"
                        "User-Agent: %s\r\n"
                        "Host: %s\r\n\r\n",
                        path, DOWNLOAD_UA, host_header);
        if (rc != 0) {
            http_conn_close(&conn);
            if (rc == HTTP_ERR_CANCELED)
                break;
            continue;
        }
        http_response_t resp;
        rc = http_read_headers(&conn, &resp, &t->stop, err, sizeof(err));
        if (rc != 0) {
            http_conn_close(&conn);
            if (rc == HTTP_ERR_CANCELED)
                break;
            continue;
        }
        atomic_store_explicit(&t->status, resp.status, memory_order_relaxed);
        if (resp.status < 200 || resp.status >= 400) {
            if (resp.status == 403)
                atomic_store_explicit(&t->fatal, true, memory_order_relaxed);
            http_conn_close(&conn);
            break;
        }
        char buf[65536];
        while (!stop_requested(&t->stop) && !stop_requested(&t->fatal) &&
               mono_ms() < w->deadline_ms) {
            int n = http_read_body(&conn, buf, sizeof(buf), &t->stop);
            if (n <= 0)
                break;
            atomic_fetch_add_explicit(&t->total, (uint64_t)n, memory_order_relaxed);
            atomic_fetch_add_explicit(&t->sample, (uint64_t)n, memory_order_relaxed);
        }
        http_conn_close(&conn);
    }
    return NULL;
}

/* Returns the 12-digit random upload filename suffix. */
static uint64_t random_filename_suffix(void)
{
    uint8_t b[6];
    rand_bytes(b, sizeof(b));
    uint64_t v = 0;
    for (size_t i = 0; i < sizeof(b); i++)
        v = v * 256 + b[i];
    return v % 1000000000000ull;
}

/* Sends multipart uploads and counts confirmed payload bytes. */
static void *upload_worker(void *arg)
{
    worker_arg_t *w = arg;
    transfer_t *t = w->t;
    const transfer_cfg_t *cfg = w->cfg;
    const node_t *node = cfg->node;
    char host_header[320];
    make_host_header(node, host_header, sizeof(host_header));
    url_t u;
    make_node_url(node, &u);

    /* Multipart framing matches the app's hardcoded boundary and field name. */
    char prefix[320];
    snprintf(prefix, sizeof(prefix),
             "--" UPLOAD_BOUNDARY "\r\n"
             "Content-Disposition: form-data; name=\"upload\"; filename=\"SPEED_%012llu\"\r\n"
             "Content-Type: application/octet-stream\r\n\r\n",
             (unsigned long long)random_filename_suffix());
    size_t prefix_len = strlen(prefix);
    static const char suffix[] = "\r\n--" UPLOAD_BOUNDARY "--\r\n";
    size_t suffix_len = sizeof(suffix) - 1;

    char payload[UPLOAD_CHUNK];
    memset(payload, 0xAA, sizeof(payload));

    while (!stop_requested(&t->stop) && !stop_requested(&t->fatal) &&
           mono_ms() < w->deadline_ms) {
        int active = atomic_load_explicit(&t->active_workers, memory_order_relaxed);
        if (w->id >= active) {
            sleep_ms(10);
            continue;
        }
        uint64_t size = atomic_load_explicit(&t->request_size, memory_order_relaxed);
        if (size < UPLOAD_MIN)
            size = UPLOAD_MIN;
        if (size > UPLOAD_MAX)
            size = UPLOAD_MAX;

        uint64_t content_len = (uint64_t)prefix_len + size + (uint64_t)suffix_len;
        uint64_t started = mono_ms();

        http_conn_t conn;
        http_conn_init(&conn);
        char err[192];
        int rc = http_connect(&conn, &u, CONNECT_TIMEOUT_MS, IO_TIMEOUT_MS,
                              cfg->ca_file, &t->stop, err, sizeof(err));
        if (rc != 0) {
            http_conn_close(&conn);
            if (rc == HTTP_ERR_CANCELED)
                break;
            sleep_ms(50);
            continue;
        }
        rc = http_sendf(&conn, &t->stop,
                        "POST /speed/doAnalsLoad.do HTTP/1.1\r\n"
                        "Key: %s\r\n"
                        "Content-Type: multipart/form-data;boundary=" UPLOAD_BOUNDARY "\r\n"
                        "User-Agent: %s\r\n"
                        "Cache-Control: no-cache\r\n"
                        "Charset: UTF-8\r\n"
                        "Accept: */*\r\n"
                        "Content-Length: %llu\r\n"
                        "Connection: close\r\n"
                        "Host: %s\r\n\r\n",
                        cfg->session->key, UPLOAD_UA,
                        (unsigned long long)content_len, host_header);
        if (rc == 0)
            rc = http_send_all(&conn, prefix, prefix_len, &t->stop);
        uint64_t left = size;
        while (rc == 0 && left > 0 && !stop_requested(&t->stop) &&
               !stop_requested(&t->fatal) && mono_ms() < w->deadline_ms) {
            size_t chunk = (size_t)st_min((uint64_t)sizeof(payload), left);
            rc = http_send_all(&conn, payload, chunk, &t->stop);
            if (rc != 0)
                break;
            atomic_fetch_add_explicit(&t->payload_sent, chunk, memory_order_relaxed);
            atomic_fetch_add_explicit(&t->total, chunk, memory_order_relaxed);
            atomic_fetch_add_explicit(&t->sample, chunk, memory_order_relaxed);
            left -= chunk;
        }
        if (rc == 0 && left > 0) {
            http_conn_close(&conn);
            continue;
        }
        if (rc == 0 && left == 0)
            rc = http_send_all(&conn, suffix, suffix_len, &t->stop);
        if (rc != 0) {
            http_conn_close(&conn);
            if (rc == HTTP_ERR_CANCELED)
                break;
            continue;
        }

        http_response_t resp;
        rc = http_read_headers(&conn, &resp, &t->stop, err, sizeof(err));
        if (rc != 0) {
            http_conn_close(&conn);
            if (rc == HTTP_ERR_CANCELED)
                break;
            continue;
        }
        atomic_store_explicit(&t->status, resp.status, memory_order_relaxed);
        /* Only a 2xx response confirms this request's payload. */
        if (resp.status >= 200 && resp.status < 300) {
            atomic_fetch_add_explicit(&t->confirmed, size, memory_order_relaxed);
            observe_upload_request(t, size, mono_ms() - started);
            http_discard(&conn, 64 * 1024, &t->stop);
        } else if (resp.status == 403) {
            atomic_store_explicit(&t->fatal, true, memory_order_relaxed);
            http_conn_close(&conn);
            break;
        }
        http_conn_close(&conn);
    }
    return NULL;
}

/* Initializes atomics, the sampler window and live state. */
static void transfer_init(transfer_t *t, const transfer_cfg_t *cfg, bool upload)
{
    memset(t, 0, sizeof(*t));
    atomic_init(&t->total, 0);
    atomic_init(&t->confirmed, 0);
    atomic_init(&t->payload_sent, 0);
    atomic_init(&t->sample, 0);
    atomic_init(&t->status, 0);
    atomic_init(&t->active_workers, upload ? 1 : cfg->threads);
    atomic_init(&t->max_workers, cfg->threads);
    atomic_init(&t->request_size, UPLOAD_MIN);
    atomic_init(&t->stop, false);
    atomic_init(&t->fatal, false);
    atomic_init(&t->stable, false);
    t->duration_ms = cfg->duration_ms;
    t->upload = upload;
    t->state = cfg->state;
    t->state_path = cfg->state_path;
    t->started_ms = mono_ms();
    t->adapt_ms = t->started_ms;
    welford_init(&t->welford, 5.0, SAMPLE_INTERVAL_MS / 1000.0);
    if (cfg->state != NULL) {
        cfg->state->current_mbps = 0.0;
        cfg->state->progress = 0.0;
    }
}

/* Releases the sampler allocation. */
static void transfer_destroy(transfer_t *t)
{
    welford_free(&t->welford);
}

/* Starts workers and the sampler, waits for the window and maps the result. */
static int run_transfer(const transfer_cfg_t *cfg, transfer_result_t *res,
                        bool upload)
{
    memset(res, 0, sizeof(*res));
    if (cfg->threads <= 0) {
        snprintf(res->error, sizeof(res->error), "no worker threads configured");
        res->error_kind = TRANSFER_NETWORK;
        return -1;
    }

    transfer_t t;
    transfer_init(&t, cfg, upload);
    if (t.welford.cap <= 0) {
        snprintf(res->error, sizeof(res->error), "out of memory");
        res->error_kind = TRANSFER_NETWORK;
        return -1;
    }

    uint64_t deadline = t.started_ms + (uint64_t)cfg->duration_ms;
    pthread_t sampler;
    bool sampler_started = pthread_create(&sampler, NULL, sampler_worker, &t) == 0;

    pthread_t *workers = calloc((size_t)cfg->threads, sizeof(*workers));
    worker_arg_t *args = calloc((size_t)cfg->threads, sizeof(*args));
    int started = 0;
    if (workers != NULL && args != NULL) {
        for (int i = 0; i < cfg->threads; i++) {
            args[i].t = &t;
            args[i].cfg = cfg;
            args[i].id = i;
            args[i].deadline_ms = deadline;
            if (pthread_create(&workers[started], NULL,
                               upload ? upload_worker : download_worker,
                               &args[started]) == 0)
                started++;
        }
    }

    if (started == 0) {
        snprintf(res->error, sizeof(res->error), "cannot start measurement threads");
        res->error_kind = TRANSFER_NETWORK;
    } else {
        /* Wait for the window, an early 403, a stable sampler or cancellation. */
        while (mono_ms() < deadline) {
            if (stop_requested(cfg->external_stop) ||
                atomic_load_explicit(&t.fatal, memory_order_relaxed) ||
                atomic_load_explicit(&t.stable, memory_order_relaxed))
                break;
            sleep_ms(20);
        }
    }
    bool start_failed = started == 0;
    atomic_store_explicit(&t.stop, true, memory_order_relaxed);
    for (int i = 0; i < started; i++)
        pthread_join(workers[i], NULL);
    if (sampler_started)
        pthread_join(sampler, NULL);
    free(workers);
    free(args);

    res->bytes = atomic_load_explicit(&t.total, memory_order_relaxed);
    res->confirmed = atomic_load_explicit(&t.confirmed, memory_order_relaxed);
    res->bps = t.ewma_bps;
    res->max_bps = (double)t.max_bps;
    res->status_code = atomic_load_explicit(&t.status, memory_order_relaxed);

    /* Map the transport outcome to the error kind main reports. */
    if (stop_requested(cfg->external_stop)) {
        res->error_kind = TRANSFER_CANCELED;
        snprintf(res->error, sizeof(res->error), "cancelled");
    } else if (atomic_load_explicit(&t.fatal, memory_order_relaxed)) {
        res->error_kind = TRANSFER_REJECTED;
        snprintf(res->error, sizeof(res->error),
                 "node rejected the %s (HTTP 403)",
                 upload ? "upload" : "download");
    } else if (start_failed) {
        /* Keep the thread creation error. */
    } else if (upload) {
        if (res->confirmed == 0) {
            if (res->status_code == 403) {
                res->error_kind = TRANSFER_REJECTED;
                snprintf(res->error, sizeof(res->error),
                         "node rejected the upload (HTTP 403)");
            } else {
                res->error_kind = TRANSFER_NO_DATA;
                snprintf(res->error, sizeof(res->error),
                         "upload rejected or unreachable");
            }
        }
    } else if (res->bytes == 0) {
        if (res->status_code == 403) {
            res->error_kind = TRANSFER_REJECTED;
            snprintf(res->error, sizeof(res->error),
                     "node rejected the download (HTTP 403)");
        } else if (res->status_code != 0 && res->status_code != 200) {
            res->error_kind = TRANSFER_PROTOCOL;
            snprintf(res->error, sizeof(res->error), "download answered HTTP %d",
                     res->status_code);
        } else {
            res->error_kind = TRANSFER_NO_DATA;
            snprintf(res->error, sizeof(res->error),
                     "no data received (rejected or unreachable)");
        }
    }

    transfer_destroy(&t);
    return res->error_kind == TRANSFER_OK ? 0 : -1;
}

/* Runs one download measurement window. */
int transfer_download(const transfer_cfg_t *cfg, transfer_result_t *res)
{
    return run_transfer(cfg, res, false);
}

/* Runs one upload measurement window. */
int transfer_upload(const transfer_cfg_t *cfg, transfer_result_t *res)
{
    return run_transfer(cfg, res, true);
}