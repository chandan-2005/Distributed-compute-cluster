#ifndef SCHED_STATE_H
#define SCHED_STATE_H

#include <stdint.h>
#include "common/protocol.h"

#define MAX_HASHES 128
#define MAX_CONNS    256
#define MAX_WORKERS  64
#define MAX_JOBS     65536

typedef enum { CONN_UNKNOWN, CONN_CLIENT, CONN_WORKER } conn_type_t;

typedef struct {
    int         fd;                 /* -1 = free slot */
    conn_type_t type;
    char        username[MAX_USERNAME_LEN];
    uint32_t    worker_id;          /* if CONN_WORKER */
    char       *inbuf;              /* grows as needed */
    size_t      in_len, in_cap;
    char       *outbuf;             /* pending bytes to send (POLLOUT) */
    size_t      out_len, out_cap, out_sent;
    uint32_t    following_job;      /* logs -f target, 0 = none */
} conn_t;


typedef struct {
    uint32_t id;
    char    *out;          /* last 64 KB of output, malloc'd lazily */
    uint32_t out_len;
    uint32_t ndeps;
    uint32_t hold_for;      /* P1 job this preempted job must wait for, 0 = none */
    uint32_t dep_ids[MAX_DEPS];     /* resolved job ids (groups already expanded) */
    int      conn_idx;              /* owning client's conn slot, -1 if gone */
    char     owner[MAX_USERNAME_LEN];
    char     path[MAX_PATH_LEN];
    char cancel_by[MAX_USERNAME_LEN];   /* set while a cancel kill is in flight */
    
    long long queued_ms;            /* when it last became QUEUED */
    uint32_t cores, ram_mb, gpu, time_sec, prio;
    uint32_t preemptible, group_id;
    job_state_t state;
    uint32_t quota_logged;      /* job id we last logged skipping this job for */
    long long aged_epoch_ms;    /* queued_ms that aged_levels was counted for */
    long long aged_levels;      /* aging steps already logged for that wait */
    
    long long submit_ms;
    char      sha[SHA_FIELD_LEN];   /* content hash of path, "" if not a file */
    long long bin_mtime, bin_size;  /* so we only rehash when the file changes */
    uint32_t attempt;
    uint32_t worker_id;             /* 0 = none */
    
    uint32_t cur_ram_mb, peak_ram_mb, page_faults, cpu_time_ms;
    char     reason[MAX_REASON_LEN];
    unsigned char *ckpt;            /* latest checkpoint, malloc'd, NULL = none */
    uint32_t ckpt_size, ckpt_number;
    long long ckpt_ms;              /* when it arrived */
    int migrating;                  /* migrate sent, waiting for the worker to stop it */
    uint32_t migrated_from;         /* worker it was just moved off, 0 = none */
    /* later milestones: output ring buffer, migrated_from */
} job_t;

typedef struct {
    uint32_t id;
    int      conn_idx;
    worker_state_t state;
    char     hashes[MAX_HASHES][SHA_FIELD_LEN];   /* binaries this worker has cached */
    uint32_t nhashes;
    uint32_t cores_total, cores_free;
    uint32_t ram_total, ram_free;
    uint32_t gpu_total, gpu_free;
    long long last_hb_ms;
    uint32_t missed;
    uint32_t cpu_load, running_jobs;
} worker_t;

#endif