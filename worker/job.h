#ifndef JOB_H
#define JOB_H

#include <stdint.h>
#include <sys/types.h>
#include <stddef.h>

#include "common/protocol.h"  // MAX_PATH_LEN, MAX_DEPS

#define HEADER_LEN 10
#define MAX_BODY_LEN 1024
#define MAX_FRAME_LEN (HEADER_LEN + MAX_BODY_LEN)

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

    // Received jobs
    Job *jobs;
    int job_count;

    // TCP receive state
    unsigned char rx_buffer[MAX_FRAME_LEN];
    size_t rx_used;

} WorkerState;

#endif