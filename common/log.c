#include <stdio.h>
#include <time.h>
#include <stdarg.h>

#include "log.h"

void log_line(const char *component, const char *format, ...)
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

    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);

    printf("\n");
    fflush(stdout);

    funlockfile(stdout);
}
