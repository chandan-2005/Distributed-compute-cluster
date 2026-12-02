#ifndef TELEMETRY_H
#define TELEMETRY_H

#include <stdint.h>
#include "job.h"

/*
 * Reads a running job's real numbers from the OS (Section 5D):
 *   Linux : /proc/<pid>/stat and /proc/<pid>/statm
 *   macOS : proc_pidinfo(PROC_PIDTASKINFO)
 * and stores them in job->cur_ram_mb, job->page_faults and
 * job->cpu_time_ms.  job->peak_ram_mb is raised whenever a new maximum
 * is seen, so call this often (every monitor tick) to keep the peak
 * accurate: it cannot be read once the process has been reaped.
 *
 * Returns 0 on success.  Returns -1 (leaving the old values untouched)
 * if the job has no process or the process cannot be read.
 */
int update_job_telemetry(Job *job);

/* Whole-machine CPU load, 0..100: getloadavg() / cores * 100, capped. */
uint32_t get_cpu_load_pct(void);

#endif