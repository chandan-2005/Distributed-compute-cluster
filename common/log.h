#ifndef LOG_H
#define LOG_H

/* Lets the compiler catch format/argument mismatches in log calls. */
#if defined(__GNUC__) || defined(__clang__)
#define LOG_PRINTF(fmt_idx, arg_idx) \
    __attribute__((format(printf, fmt_idx, arg_idx)))
#else
#define LOG_PRINTF(fmt_idx, arg_idx)
#endif

/* The component is printed verbatim (it is NOT a format string). */
void log_line(const char *component, const char *format, ...)
    LOG_PRINTF(2, 3);

/*
 * Logs with the tag "[WORKER <id>]", or plain "[WORKER]" while
 * worker_id < 0 (i.e. before registration).
 */
void log_worker(int worker_id, const char *format, ...)
    LOG_PRINTF(2, 3);

#endif
