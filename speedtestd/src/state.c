/* State JSON serialization and atomic replacement. */
#include "state.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "json.h"
#include "util.h"

/* Initializes a state object for a new run. */
void state_init(state_t *st, const char *backend)
{
    memset(st, 0, sizeof(*st));
    st->schema = 1;
    st->pid = (int)getpid();
    snprintf(st->phase, sizeof(st->phase), "IDLE");
    snprintf(st->backend, sizeof(st->backend), "%s",
             backend != NULL && *backend != '\0' ? backend : "global");
    st->started_at = unix_seconds();
    st->updated_at = st->started_at;
    st->progress = 0.0;
}

/* Copies a phase name into the state. */
void state_set_phase(state_t *st, const char *phase)
{
    snprintf(st->phase, sizeof(st->phase), "%s", phase);
}

/* Replaces NaN/Inf with 0 so the JSON stays valid. */
static double finite_or_zero(double v)
{
    return isfinite(v) ? v : 0.0;
}

/* Serializes the state and replaces the file atomically. */
bool state_write(const char *path, state_t *st, char *err, size_t errlen)
{
    st->updated_at = unix_seconds();
    sbuf_t b;
    sbuf_init(&b);
    /* Build the JSON by hand so field order and number formatting stay stable. */
    bool ok = sbuf_appendf(&b,
        "{\"schema\":%d,\"pid\":%d,\"phase\":\"%s\",\"backend\":\"%s\","
        "\"started_at\":%lld,\"updated_at\":%lld,"
        "\"isp\":",
        st->schema, st->pid, st->phase, st->backend,
        (long long)st->started_at, (long long)st->updated_at);
    ok = ok && json_escape_append(&b, st->isp);
    ok = ok && sbuf_append_str(&b, ",\"ip\":");
    ok = ok && json_escape_append(&b, st->ip);
    ok = ok && sbuf_append_str(&b, ",\"sponsor\":");
    ok = ok && json_escape_append(&b, st->sponsor);
    ok = ok && sbuf_append_str(&b, ",\"server\":");
    ok = ok && json_escape_append(&b, st->server);
    ok = ok && sbuf_appendf(&b,
        ",\"ping_ms\":%.2f,\"jitter_ms\":%.2f,\"download_mbps\":%.2f,"
        "\"upload_mbps\":%.2f,\"current_mbps\":%.2f,\"progress\":%.3f,\"error\":",
        finite_or_zero(st->ping_ms), finite_or_zero(st->jitter_ms),
        finite_or_zero(st->download_mbps), finite_or_zero(st->upload_mbps),
        finite_or_zero(st->current_mbps), finite_or_zero(st->progress));
    if (st->error[0] != '\0')
        ok = ok && json_escape_append(&b, st->error);
    else
        ok = ok && sbuf_append_str(&b, "null");
    ok = ok && sbuf_append_str(&b, ",\"failed_phase\":");
    if (st->failed_phase[0] != '\0')
        ok = ok && json_escape_append(&b, st->failed_phase);
    else
        ok = ok && sbuf_append_str(&b, "null");
    ok = ok && sbuf_append_str(&b, "}\n");

    /* write_file_atomic() gives readers a complete old or new file. */
    bool written = false;
    if (ok)
        written = write_file_atomic(path, b.data, b.len, err, errlen);
    else
        snprintf(err, errlen, "out of memory building state JSON");
    sbuf_free(&b);
    return written;
}