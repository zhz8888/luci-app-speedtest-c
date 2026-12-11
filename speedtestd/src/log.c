#include "log.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static FILE *log_fp;
static bool log_verbose;
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;

void log_init(const char *path, bool verbose)
{
    log_verbose = verbose;
    if (path != NULL && *path != '\0') {
        log_fp = fopen(path, "a");
        if (log_fp != NULL) {
            setvbuf(log_fp, NULL, _IOLBF, 0);
            return;
        }
    }
    log_fp = stderr;
}

void log_close(void)
{
    pthread_mutex_lock(&log_lock);
    if (log_fp != NULL && log_fp != stderr) {
        fclose(log_fp);
        log_fp = NULL;
    }
    pthread_mutex_unlock(&log_lock);
}

static void log_write(const char *level, const char *fmt, va_list ap)
{
    char stamp[32];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm);

    pthread_mutex_lock(&log_lock);
    FILE *fp = log_fp != NULL ? log_fp : stderr;
    fprintf(fp, "%s %-5s ", stamp, level);
    vfprintf(fp, fmt, ap);
    fputc('\n', fp);
    fflush(fp);
    pthread_mutex_unlock(&log_lock);
}

void log_debug(const char *fmt, ...)
{
    if (!log_verbose)
        return;
    va_list ap;
    va_start(ap, fmt);
    log_write("DEBUG", fmt, ap);
    va_end(ap);
}

void log_info(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_write("INFO", fmt, ap);
    va_end(ap);
}

void log_warn(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_write("WARN", fmt, ap);
    va_end(ap);
}

void log_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_write("ERROR", fmt, ap);
    va_end(ap);
}