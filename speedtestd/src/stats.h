#ifndef SPEEDTEST_STATS_H
#define SPEEDTEST_STATS_H

#include <stdbool.h>
#include <stddef.h>

/* Moving-window Welford statistics with EWMA, ported from the Go client so
 * that the reported rates match it. All rates are bytes per second. */
typedef struct {
    int cap;
    int n;
    int erase;
    double *vector;
    double *moving;
    double mean;
    double sum;
    double moving_avg;
    double ewma_mean;
    double stddev;
    double cv;
    double beta;
    int stable;
    int steps;
    int stable_threshold;
    int min_steps;
} welford_t;

void welford_init(welford_t *w, double cycle_seconds, double frequency_seconds);
void welford_free(welford_t *w);
bool welford_update(welford_t *w, double global_avg, double value);
double welford_ewma(const welford_t *w);

typedef struct {
    double *samples;
    size_t count;
    size_t cap;
    int attempts;
    int failures;
} ping_stats_t;

void ping_stats_init(ping_stats_t *s);
void ping_stats_free(ping_stats_t *s);
void ping_stats_add(ping_stats_t *s, double ms);
void ping_stats_fail(ping_stats_t *s);
void ping_stats_summary(const ping_stats_t *s, double *avg, double *min,
                        double *max, double *jitter, double *loss_pct);

#endif