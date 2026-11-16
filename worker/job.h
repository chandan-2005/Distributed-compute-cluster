
#ifndef JOB_H
#define JOB_H

#include <stdint.h>
#include <sys/types.h>

#include "common/protocol.h"  // MAX_PATH_LEN, MAX_DEPS

typedef enum {
    JOB_RECEIVED,
    JOB_STARTING,
    JOB_RUNNING,
    JOB_COMPLETED,
    JOB_FAILED
} JobStatus;

typedef struct Job {
    uint32_t job_id;
    pid_t pid;

    // Executable information
    char *executable_path;
    char **argv;
    int argc;

    // Submission requirements
    char path[MAX_PATH_LEN];
    uint32_t cores;
    uint32_t ram_mb;
    uint32_t gpu;
    uint32_t time_sec;
    uint32_t prio;

    // Advanced scheduling fields
    uint32_t preemptible;
    uint32_t every_sec;
    uint32_t group_id;
    uint32_t ndeps;
    uint32_t dep_ids[MAX_DEPS];
    uint32_t ndep_groups;
    uint32_t dep_groups[MAX_DEPS];

    // Runtime information
    int output_fd;
    JobStatus status;

    // Linked list
    struct Job *next;

} Job;

typedef struct {
    int worker_id;
    int scheduler_fd;

    Job *jobs;
    int job_count;

} WorkerState;

#endif
