#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/types.h>

#ifdef __APPLE__
#include <libproc.h>
#include <mach/mach_time.h>
#endif

#include "telemetry.h"

#define BYTES_PER_MB (1024ULL * 1024ULL)

static uint32_t clamp_u32(uint64_t value)
{
    return value > UINT32_MAX ? UINT32_MAX : (uint32_t)value;
}

/* Rounds up so a tiny but live process shows 1 MB rather than 0. */
static uint32_t bytes_to_mb(uint64_t bytes)
{
    return clamp_u32((bytes + BYTES_PER_MB - 1) / BYTES_PER_MB);
}

// --------------------------------------------------
// Per-process readers
// --------------------------------------------------

#ifdef __linux__

static int read_process(pid_t pid,
                        uint64_t *rss_bytes,
                        uint64_t *faults,
                        uint64_t *cpu_ms)
{
    char path[64];
    char line[1024];

    /* /proc/<pid>/stat: faults and CPU time. */
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);

    FILE *f = fopen(path, "r");

    if (f == NULL)
        return -1;

    if (fgets(line, sizeof(line), f) == NULL) {
        fclose(f);
        return -1;
    }

    fclose(f);

    /* The command name (field 2) may contain spaces and ')', so parse
     * from the LAST ')'.  What follows is: state ppid pgrp session
     * tty_nr tpgid flags minflt cminflt majflt cmajflt utime stime. */
    char *after_name = strrchr(line, ')');

    if (after_name == NULL)
        return -1;

    unsigned long minflt, majflt, utime, stime;

    if (sscanf(after_name + 1,
               " %*c %*d %*d %*d %*d %*d %*u %lu %*u %lu %*u %lu %lu",
               &minflt, &majflt, &utime, &stime) != 4)
        return -1;

    long ticks = sysconf(_SC_CLK_TCK);

    if (ticks <= 0)
        ticks = 100;

    *faults = (uint64_t)minflt + (uint64_t)majflt;
    *cpu_ms = ((uint64_t)utime + (uint64_t)stime) * 1000ULL /
              (uint64_t)ticks;

    /* /proc/<pid>/statm: "size resident shared ..." in pages. */
    snprintf(path, sizeof(path), "/proc/%d/statm", (int)pid);

    f = fopen(path, "r");

    if (f == NULL)
        return -1;

    unsigned long resident_pages;

    if (fscanf(f, "%*u %lu", &resident_pages) != 1) {
        fclose(f);
        return -1;
    }

    fclose(f);

    long page_size = sysconf(_SC_PAGESIZE);

    if (page_size <= 0)
        page_size = 4096;

    *rss_bytes = (uint64_t)resident_pages * (uint64_t)page_size;

    return 0;
}

#elif defined(__APPLE__)

static int read_process(pid_t pid,
                        uint64_t *rss_bytes,
                        uint64_t *faults,
                        uint64_t *cpu_ms)
{
    struct proc_taskinfo info;

    int n = proc_pidinfo(pid, PROC_PIDTASKINFO, 0,
                         &info, (int)sizeof(info));

    if (n != (int)sizeof(info))
        return -1;

    /* CPU times are in mach absolute-time units (not always ns). */
    mach_timebase_info_data_t timebase;

    mach_timebase_info(&timebase);

    if (timebase.denom == 0)
        return -1;

    uint64_t ticks = info.pti_total_user + info.pti_total_system;
    uint64_t ns = ticks * timebase.numer / timebase.denom;

    *rss_bytes = info.pti_resident_size;
    *faults = (uint64_t)info.pti_faults;
    *cpu_ms = ns / 1000000ULL;

    return 0;
}

#else

static int read_process(pid_t pid,
                       uint64_t *rss_bytes,
                       uint64_t *faults,
                       uint64_t *cpu_ms)
{
    (void)pid; (void)rss_bytes; (void)faults; (void)cpu_ms;
    return -1;
}

#endif

// --------------------------------------------------
// Public API
// --------------------------------------------------

int update_job_telemetry(Job *job)
{
    if (job == NULL || job->pid <= 0)
        return -1;

    uint64_t rss_bytes, faults, cpu_ms;

    if (read_process(job->pid, &rss_bytes, &faults, &cpu_ms) < 0)
        return -1;

    job->cur_ram_mb   = bytes_to_mb(rss_bytes);
    job->page_faults  = clamp_u32(faults);
    job->cpu_time_ms  = clamp_u32(cpu_ms);

    if (job->cur_ram_mb > job->peak_ram_mb)
        job->peak_ram_mb = job->cur_ram_mb;

    return 0;
}

uint32_t get_cpu_load_pct(void)
{
    double load;

    if (getloadavg(&load, 1) != 1)
        return 0;

    long cores = sysconf(_SC_NPROCESSORS_ONLN);

    if (cores <= 0)
        cores = 1;

    double pct = load / (double)cores * 100.0;

    if (pct < 0.0)
        pct = 0.0;

    if (pct > 100.0)
        pct = 100.0;

    return (uint32_t)(pct + 0.5);
}