#include <stdio.h>
#include <time.h>
#include <stdarg.h>

#include "common/log.h"

static void vlog_line(const char *component,
                      const char *format,
                      va_list args)
    __attribute__((format(printf, 2, 0)));

static void vlog_line(const char *component,
                      const char *format,
                      va_list args)
{
    time_t now = time(NULL);
    struct tm time_info;

    if (localtime_r(&now, &time_info) == NULL)
        return;

    flockfile(stdout);

    printf("[%02d:%02d:%02d] %s ",
           time_info.tm_hour,
           time_info.tm_min,
           time_info.tm_sec,
           component);

    vprintf(format, args);

    printf("\n");
    fflush(stdout);

    funlockfile(stdout);
}

void log_line(const char *component, const char *format, ...)
{
    va_list args;

    va_start(args, format);
    vlog_line(component, format, args);
    va_end(args);
}

void log_worker(int worker_id, const char *format, ...)
{
    char tag[32];
    va_list args;

    if (worker_id >= 0)
        snprintf(tag, sizeof(tag), "[WORKER %d]", worker_id);
    else
        snprintf(tag, sizeof(tag), "[WORKER]");

    va_start(args, format);
    vlog_line(tag, format, args);
    va_end(args);
}
