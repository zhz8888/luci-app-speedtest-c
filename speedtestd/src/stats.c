/* Welford moving-window statistics and ping summaries. */
#include "stats.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Allocates the ring buffers and derives the EWMA parameters. */
void welford_init(welford_t *w, double cycle_seconds, double frequency_seconds)
{
    memset(w, 0, sizeof(*w));
    int size = (int)(cycle_seconds / frequency_seconds);
    if (size < 1)
        size = 1;
    w->cap = size;
    w->stable_threshold = size / 3;
    w->min_steps = size * 2;
    w->beta = 2.0 / ((double)size + 1.0);
    w->vector = calloc((size_t)size, sizeof(*w->vector));
    w->moving = calloc((size_t)size, sizeof(*w->moving));
    if (w->vector == NULL || w->moving == NULL) {
        free(w->vector);
        free(w->moving);
        w->vector = w->moving = NULL;
        w->cap = 0;
    }
}

/* Releases the ring buffers. */
void welford_free(welford_t *w)
{
    free(w->vector);
    free(w->moving);
    w->vector = w->moving = NULL;
}

/* Sample variance of the global-average window. */
static double welford_variance(const welford_t *w)
{
    if (w->n < 2)
        return 0.0;
    return w->sum / (double)(w->n - 1);
}

/* Adds one sample and reports window stability. */
bool welford_update(welford_t *w, double global_avg, double value)
{
    if (w->cap <= 0 || w->vector == NULL)
        return false;
    double scaled = value;
    if (w->n == w->cap) {
        double delta = w->vector[w->erase] - w->mean;
        w->mean -= delta / (double)(w->n - 1);
        w->sum -= delta * (w->vector[w->erase] - w->mean);
        if (w->sum < 0)
            w->sum = 0;
        w->vector[w->erase] = global_avg;
        w->moving_avg -= w->moving[w->erase];
        w->moving[w->erase] = scaled;
        w->moving_avg += scaled;
        w->erase = (w->erase + 1) % w->cap;
    } else {
        w->vector[w->n] = global_avg;
        w->moving[w->n] = scaled;
        w->moving_avg += scaled;
        w->n++;
    }
    double delta = global_avg - w->mean;
    w->mean += delta / (double)w->n;
    w->sum += delta * (global_avg - w->mean);
    w->stddev = sqrt(welford_variance(w));
    if (w->mean != 0)
        w->cv = w->stddev / w->mean;
    w->ewma_mean = scaled * w->beta + w->ewma_mean * (1.0 - w->beta);
    if (w->n == w->cap && w->cv < 0.03)
        w->stable++;
    else if (w->stable > 0)
        w->stable--;
    w->steps++;
    return w->stable >= w->stable_threshold && w->steps > w->min_steps;
}

/* Blends the EWMA and the moving-window mean. */
double welford_ewma(const welford_t *w)
{
    if (w->n <= 0)
        return 0.0;
    return w->ewma_mean * 0.5 + (w->moving_avg / (double)w->n) * 0.5;
}

/* Initializes an empty RTT sample set. */
void ping_stats_init(ping_stats_t *s)
{
    memset(s, 0, sizeof(*s));
}

/* Releases the RTT samples. */
void ping_stats_free(ping_stats_t *s)
{
    free(s->samples);
    s->samples = NULL;
    s->count = s->cap = 0;
}

/* Records a successful RTT. */
void ping_stats_add(ping_stats_t *s, double ms)
{
    s->attempts++;
    if (s->count == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 16;
        double *p = realloc(s->samples, cap * sizeof(*p));
        if (p == NULL) {
            s->failures++;
            return;
        }
        s->samples = p;
        s->cap = cap;
    }
    s->samples[s->count++] = ms;
}

/* Records a failed probe. */
void ping_stats_fail(ping_stats_t *s)
{
    s->attempts++;
    s->failures++;
}

/* Computes mean/min/max/jitter/loss from the samples. */
void ping_stats_summary(const ping_stats_t *s, double *avg, double *min,
                        double *max, double *jitter, double *loss_pct)
{
    *avg = -1.0;
    *min = 0.0;
    *max = 0.0;
    *jitter = 0.0;
    *loss_pct = 100.0;
    if (s->count == 0)
        return;

    double sum = 0.0;
    double lo = s->samples[0], hi = s->samples[0];
    for (size_t i = 0; i < s->count; i++) {
        double v = s->samples[i];
        sum += v;
        if (v < lo)
            lo = v;
        if (v > hi)
            hi = v;
    }
    *avg = sum / (double)s->count;
    *min = lo;
    *max = hi;
    if (s->count > 1) {
        double jsum = 0.0;
        for (size_t i = 1; i < s->count; i++)
            jsum += fabs(s->samples[i] - s->samples[i - 1]);
        *jitter = jsum / (double)(s->count - 1);
    }
    if (s->attempts > 0)
        *loss_pct = (double)s->failures / (double)s->attempts * 100.0;
}