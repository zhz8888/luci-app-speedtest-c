#ifndef SPEEDTEST_STATS_H
#define SPEEDTEST_STATS_H

/*
 * Moving-window Welford statistics with EWMA, ported from the Go client so
 * that the reported rates match it. All rates are bytes per second.
 */

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    int cap;                  /* window size in samples (cycle / frequency) */
    int n;                    /* samples seen, capped at cap */
    int erase;                /* next ring slot to replace */
    double *vector;           /* ring of global-average samples */
    double *moving;           /* ring of rate samples (instant or global) */
    double mean;              /* Welford mean of vector */
    double sum;               /* Welford sum of squared deviations */
    double moving_avg;        /* sum of the current moving window */
    double ewma_mean;         /* exponentially weighted mean */
    double stddev;            /* sqrt(variance), cached after each update */
    double cv;                /* coefficient of variation (stddev / mean) */
    double beta;              /* EWMA smoothing factor, 2 / (cap + 1) */
    int stable;               /* stability credit; increments on stable samples,
                                 otherwise decrements toward zero */
    int steps;                /* total updates */
    int stable_threshold;     /* cap / 3, required stability credit */
    int min_steps;            /* stability requires steps > 2 * cap */
} welford_t;

/* cycle_seconds / frequency_seconds determines the ring size (5 s / 50 ms = 100). */
void welford_init(welford_t *w, double cycle_seconds, double frequency_seconds);
void welford_free(welford_t *w);
/*
 * Feeds one sample. `global_avg` is the rate since the phase started; `value`
 * is the instantaneous rate (download) or the global average (upload). Returns
 * true once the window has been stable long enough to end the phase early.
 */
bool welford_update(welford_t *w, double global_avg, double value);
/* 50/50 blend of the EWMA and the moving-window mean, matching the Go code. */
double welford_ewma(const welford_t *w);

typedef struct {
    double *samples; /* successful RTTs in milliseconds */
    size_t count;
    size_t cap;
    int attempts;    /* probes started, including failures */
    int failures;    /* probes that timed out or errored */
} ping_stats_t;

void ping_stats_init(ping_stats_t *s);
void ping_stats_free(ping_stats_t *s);
void ping_stats_add(ping_stats_t *s, double ms);
void ping_stats_fail(ping_stats_t *s);
/*
 * Reduces the samples: mean/min/max, jitter as the mean absolute difference of
 * successive RTTs, and loss as failures / attempts * 100. With no samples the
 * mean is -1 and loss is 100.
 */
void ping_stats_summary(const ping_stats_t *s, double *avg, double *min,
                        double *max, double *jitter, double *loss_pct);

#endif
