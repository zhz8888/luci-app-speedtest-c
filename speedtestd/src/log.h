#ifndef SPEEDTEST_LOG_H
#define SPEEDTEST_LOG_H

#include <stdbool.h>
#include <stddef.h>

void log_init(const char *path, bool verbose);
void log_close(void);
void log_debug(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_info(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif