#ifndef EXECUTION_H
#define EXECUTION_H

#include "job.h"

/*
 * Creates /tmp/osn_job_<id>, stages the binary (if any), and forks the job
 * with its limits applied.  On failure the job is marked WJOB_FAILED with a
 * diagnosis (reported to the scheduler by monitor_jobs) and -1 is returned.
 */
int execute_job(Job *job, int worker_id);

/* SIGKILLs the job's process group and logs [OSN_KILLED]. */
void kill_job_process(Job *job, int worker_id);

/* Recursively removes /tmp/osn_job_<id>. */
void cleanup_job_directory(Job *job);

#endif