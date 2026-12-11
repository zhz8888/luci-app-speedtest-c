#ifndef SPEEDTEST_LOG_H
#define SPEEDTEST_LOG_H

/*
 * Line-oriented logger shared by the main thread and the transfer workers.
 * The output is serialized by a mutex; debug messages are suppressed unless
 * --verbose is set. Callers must never log tokens, IMEIs or full request URLs.
 */

#include <stdbool.h>
#include <stddef.h>

/* Opens `path` for append; an empty/NULL path logs to stderr. */
void log_init(const char *path, bool verbose);
void log_close(void);
void log_debug(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_info(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
