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
//(the memory limit is hit when its mapped memory stays at 90% of ram or
//more and nearly all of it is resident, for 3 checks in a row)
int job_memory_exhausted(Job *job);

//number of live processes in the job's process group
int job_group_size(pid_t pgid);

//a job group this big has run into the per-user process limit
#define PROCESS_PRESSURE 48

#endif
