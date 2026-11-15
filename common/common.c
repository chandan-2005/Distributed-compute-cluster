/* common.c */
#include "common.h"
#include <stdio.h>
#include <stdarg.h>
#include <time.h>
#include <pthread.h>
#include <string.h>
#include <ctype.h>


static pthread_mutex_t log_mu = PTHREAD_MUTEX_INITIALIZER;

void log_line(const char *tag, const char *fmt, ...) {
    char ts[16];
    time_t t = time(NULL); struct tm tmv; localtime_r(&t, &tmv);
    strftime(ts, sizeof ts, "%H:%M:%S", &tmv);
    pthread_mutex_lock(&log_mu);
    printf("[%s] [%s] ", ts, tag);
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    printf("\n"); fflush(stdout);
    pthread_mutex_unlock(&log_mu);
}

long long now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

const char *job_state_str(job_state_t s) {
    switch (s) {
    case JOB_QUEUED: return "QUEUED";
    case JOB_RUNNING: return "RUNNING";
    case JOB_COMPLETED: return "COMPLETED";
    case JOB_FAILED: return "FAILED";
    case JOB_CANCELLED: return "CANCELLED";
    case JOB_WAITING: return "WAITING";
    case JOB_LOST: return "LOST";
    case JOB_FAILED_PERMANENT: return "FAILED_PERMANENT";
    }
    return "UNKNOWN";
}

const char *worker_state_str(worker_state_t s) {
    switch (s) {
    case WORKER_ALIVE: return "ALIVE";
    case WORKER_SUSPECTED: return "SUSPECTED";
    case WORKER_DEAD: return "DEAD";
    case WORKER_DRAINING: return "DRAINING";
    }
    return "UNKNOWN";
}

int valid_username(const char *name) {
    size_t n = strlen(name);
    if (n < 1 || n > 31) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (!(isalnum(c) || c == '_' || c == '-' || c == '.')) return 0;
    }
    return 1;
}

void safe_strcpy(char *dst, size_t dst_size, const char *src) {
    if (dst_size == 0) return;
    strncpy(dst, src, dst_size - 1);
    dst[dst_size - 1] = '\0';
}