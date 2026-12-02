#ifndef PRESSURE_H
#define PRESSURE_H

#include <sys/types.h>

#include "job.h"

/*
 * Extra checks for limits that Linux enforces by making a system call fail,
 * not by killing the job. RLIMIT_AS turns a too-big malloc() into NULL and
 * RLIMIT_NPROC turns a fork() into EAGAIN, so a job that ignores the error
 * would otherwise be reported only as a timeout or as "Exited with code 1".
 */

//a job that has used up its address space limit and is stuck against it
//(its mapped memory stays within one allocation of ram and at least half
//of ram is resident, for 3 checks in a row)
int job_memory_exhausted(Job *job);

//number of live processes in the job's process group
int job_group_size(pid_t pgid);

//the user jobs run as
uid_t job_run_uid(void);

//number of processes owned by uid, zombies included (what RLIMIT_NPROC counts)
int user_process_count(uid_t uid);

//the per-user process count above which a job is considered to have hit its limit
#define PROCESS_LIMIT_NEAR 60

//a job group this big has run into the per-user process limit
#define PROCESS_PRESSURE 48

#endif
