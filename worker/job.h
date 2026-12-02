#ifndef JOB_H
#define JOB_H

#include <stdint.h>
#include <sys/types.h>
#include <stddef.h>
#include <sys/stat.h>

#include "../common/protocol.h"  /* MAX_PATH_LEN, SHA_FIELD_LEN, MAX_REASON_LEN, ... */

/*
 * Worker-side job states.  Prefixed with WJOB_ so they do not clash with
 * the scheduler-side job_state_t values (JOB_RUNNING, ...) in protocol.h.
 */
typedef enum {
    WJOB_RECEIVED,         /* fully assigned, ready to fork            */
    WJOB_WAITING_BINARY,   /* assignment received, binary still coming */
    WJOB_WAITING_CHECKPOINT, /* assignment received, checkpoint still coming */
    WJOB_STARTING,
    WJOB_RUNNING,
    WJOB_COMPLETED,        /* exited with code 0, report pending       */
    WJOB_FAILED,           /* failed for any reason, report pending    */
    WJOB_CANCELLED         /* killed on the scheduler's request, report pending */
} JobStatus;

/* Extra kill reason used only inside the worker (protocol.h has 1..4). */
#define WORKER_KILL_MEMORY 100
#define WORKER_KILL_PROCESSES 101

typedef struct Job {
    uint32_t job_id;
    pid_t pid;
    uint32_t attempt;

    // Executable information
    char *executable_path;      /* what is passed to execvp()            */
    char **argv;                /* NULL-terminated                       */
    int argc;

    // Submission requirements (from MSG_S_ASSIGN_JOB)
    char path[MAX_PATH_LEN];    /* file name or command name             */
    uint32_t cores;
    uint32_t ram_mb;
    uint32_t gpu;
    uint32_t time_sec;
    uint32_t prio;
    uint32_t preemptible;

    // Binary transfer
    int is_file;                /* 0 = PATH command, nothing is copied   */
    char sha[SHA_FIELD_LEN];
    char exec_name[MAX_PATH_LEN];   /* file name inside the job dir      */
    unsigned char *binary;      /* received bytes, until written to disk */
    size_t binary_size;
    int from_cache;             //1 = copy the program from the cache

    // Checkpoints (Section 14)
    uint32_t ckpt_number;       //number of the newest checkpoint
    struct stat ckpt_seen;      //the state file as it was last sent
    unsigned char *ckpt_data;   //restored state, written before the fork
    size_t ckpt_size;

    // Runtime information
    char job_dir[64];           /* /tmp/osn_job_<JobID>                  */
    int output_fd;              /* read side of output.log               */
    JobStatus status;
    off_t output_offset;
    long long last_output_check_ms;
    long long start_ms;         /* wall-clock start, for the -time limit */
    int kill_reason;            /* 0 = not killed by the worker          */
    int memory_checks;          /* checks in a row at the memory limit   */

    // Result (filled in when the job ends)
    int exit_code;
    int term_signal;
    uint32_t peak_ram_mb;

    // Live telemetry (5D), refreshed by update_job_telemetry()
    uint32_t cur_ram_mb;        /* resident memory right now             */
    uint32_t page_faults;       /* minor + major                         */
    uint32_t cpu_time_ms;       /* user + system CPU time                */

    char diagnosis[MAX_REASON_LEN];

    // Linked list
    struct Job *next;

} Job;

typedef struct {
    int worker_id;              /* -1 until the scheduler assigns one    */
    int scheduler_fd;

    // Received jobs
    Job *jobs;
    int job_count;

    // TCP receive state (grows to fit large binaries)
    unsigned char *rx_buffer;
    size_t rx_used;
    size_t rx_cap;

    // stdin (admin commands) still usable?
    int stdin_open;

    // Graceful drain (Section 9): set by the "drain" command or Ctrl+C.
    // The worker keeps its jobs and heartbeats, then exits when none left.
    int draining;

    // Heartbeat timer (0 = nothing sent yet)
    long long last_heartbeat_ms;

} WorkerState;

/*
 * Reads everything currently available on the scheduler socket and
 * handles every complete message.
 * Returns 1 = ok (socket drained), 0 = scheduler closed, -1 = error.
 */
int create_job_listener(WorkerState *worker);

Job *find_job(WorkerState *worker, uint32_t job_id);
void remove_job(WorkerState *worker, Job *job);   /* unlink + free */
void free_job(Job *job);
void free_all_jobs(WorkerState *worker);

#endif