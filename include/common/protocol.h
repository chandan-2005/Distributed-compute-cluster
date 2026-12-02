#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stdint.h>
#include <stddef.h>

/* ---- constants ---- */
#define DEFAULT_DISCOVERY_PORT   9999
#define QUEUE_CAPACITY           1024
#define MAX_USERNAME_LEN         32      /* 31 chars + NUL */
#define MAX_PATH_LEN             256
#define MAX_REASON_LEN           128
#define MAX_DEPS                 16
#define HEARTBEAT_INTERVAL_SEC   2
#define MAX_JOB_ATTEMPTS         3
#define LOG_BUFFER_BYTES         (64 * 1024)
#define MAX_PAYLOAD_BYTES        (256u * 1024 * 1024)  /* binaries can be big */
#define SUBMIT_OK          0
#define SUBMIT_QUEUE_FULL  1
#define SUBMIT_BAD_DEP     2
#define SUBMIT_INVALID     3
/* ---- states ---- */
typedef enum {
    JOB_QUEUED, JOB_RUNNING, JOB_COMPLETED, JOB_FAILED, JOB_CANCELLED,
    JOB_WAITING, JOB_LOST, JOB_FAILED_PERMANENT
} job_state_t;

typedef enum {
    WORKER_ALIVE, WORKER_SUSPECTED, WORKER_DEAD, WORKER_DRAINING
} worker_state_t;

/* ---- message framing ---- */
typedef struct {
    uint32_t type;   /* msg_type_t */
    uint32_t len;    /* payload bytes that follow */
} msg_hdr_t;
/*MSG_LOG_END carries id_req_t (the job id) and MSG_LOGIN_OK carries nothing.*/
typedef enum {
    /* client -> scheduler */
    MSG_LOGIN = 1, MSG_SUBMIT, MSG_STATUS, MSG_NODES, MSG_LOGS,
    MSG_CANCEL, MSG_MIGRATE, MSG_CRONS, MSG_CANCEL_CRON,
    /* scheduler -> client */
    MSG_LOGIN_OK, MSG_SUBMIT_REPLY, MSG_STATUS_REPLY, MSG_NODES_REPLY,
    MSG_LOG_DATA, MSG_LOG_END, MSG_EVENT, MSG_ERROR, MSG_SIMPLE_REPLY,
    MSG_CRONS_REPLY,
    MSG_W_REGISTER = 100, MSG_W_HEARTBEAT, MSG_W_OUTPUT, MSG_W_JOB_DONE,
    MSG_W_DRAIN, MSG_W_CACHE_REPORT, MSG_W_NEED_BINARY, MSG_W_CHECKPOINT,
    /* scheduler -> worker */
    MSG_S_REGISTER_OK = 200, MSG_S_ASSIGN_JOB, MSG_S_BINARY,
    MSG_S_BINARY_CACHED, MSG_S_CHECKPOINT, MSG_S_KILL_JOB, MSG_S_MIGRATE_JOB
} msg_type_t;

/* ---- payloads (fixed-size, plain data; add fields as milestones need) ---- */
typedef struct { char username[MAX_USERNAME_LEN]; } login_req_t;

typedef struct {
    char     path[MAX_PATH_LEN];
    uint32_t cores, ram_mb, gpu, time_sec, prio;
    uint32_t preemptible;
    uint32_t every_sec;          /* 0 = not cron */
    uint32_t group_id;           /* 0 = none */
    uint32_t ndeps;
    uint32_t dep_ids[MAX_DEPS];  /* job ids */
    uint32_t dep_groups[MAX_DEPS];
    uint32_t ndep_groups;
} submit_req_t;

typedef struct { int32_t ok; uint32_t job_id; char msg[MAX_REASON_LEN]; } submit_reply_t;

typedef struct { uint32_t cores, ram_mb, gpu; } register_req_t;  /* worker */
typedef struct { uint32_t worker_id; } register_ok_t;


/* ================= extra constants ================= */
#define SHA_FIELD_LEN   68      /* 64 hex chars + NUL, padded to a multiple of 4 */
#define MAX_TEXT_LEN    256
#define MAX_TELEMETRY   64      /* max jobs reported per heartbeat */

/* why a worker was told to kill a job */
typedef enum {
    KILL_CANCEL = 1, KILL_PREEMPT, KILL_MIGRATE, KILL_TIMEOUT
} kill_reason_t;

/* ================= generic small messages ================= */
/* used for: STATUS, CANCEL, MIGRATE, CANCEL_CRON (id = job id or cron id) */
typedef struct { uint32_t id; } id_req_t;

/* MSG_LOGS */
typedef struct { uint32_t job_id; uint32_t follow; } logs_req_t;

/* MSG_SIMPLE_REPLY and MSG_ERROR: ok/fail plus a human-readable line */
typedef struct { int32_t ok; char msg[MAX_TEXT_LEN]; } simple_reply_t;

/* MSG_EVENT: one "[Event] ..." line pushed to the job owner */
typedef struct { uint32_t job_id; char text[MAX_TEXT_LEN]; } event_t;

/* ================= nodes / status / crons ================= */
typedef struct {
    uint32_t worker_id, state;                 /* worker_state_t */
    uint32_t cores_free, cores_total;
    uint32_t ram_free_mb, ram_total_mb;
    uint32_t gpu_free, gpu_total;
    uint32_t running_jobs;
} node_info_t;

/* MSG_NODES_REPLY: nodes_reply_t, then count x node_info_t */
typedef struct { uint32_t count; } nodes_reply_t;

/* MSG_STATUS_REPLY */
typedef struct {
    uint32_t found;                            /* 0 = no such job */
    uint32_t job_id, state, attempt;
    uint32_t worker_id;                        /* 0 = none */
    char     owner[MAX_USERNAME_LEN];
    uint32_t cores, ram_mb, gpu, prio;
    /* live telemetry (5D) */
    uint32_t cur_ram_mb, peak_ram_mb, page_faults, cpu_time_ms;
    /* latest checkpoint (14) */
    uint32_t has_checkpoint, ckpt_number, ckpt_size, ckpt_age_sec;
    /* dependencies (8) */
    uint32_t ndeps;
    uint32_t dep_ids[MAX_DEPS];
    char     reason[MAX_REASON_LEN];           /* failure diagnosis, if any */
} status_reply_t;

/* MSG_CRONS reply: crons_reply_t, then count x cron_info_t */
typedef struct {
    uint32_t cron_id, every_sec, runs;
    char     owner[MAX_USERNAME_LEN];
    char     path[MAX_PATH_LEN];
} cron_info_t;
typedef struct { uint32_t count; } crons_reply_t;

/* ================= scheduler -> worker ================= */
/* MSG_S_ASSIGN_JOB. Sent FIRST. The flags tell the worker which
   follow-up messages to expect before it may fork:
   checkpoint (if has_checkpoint), then binary or binary-cached (if is_file). */
typedef struct {
    uint32_t job_id;
    uint32_t cores, ram_mb, gpu, time_sec, prio;
    uint32_t preemptible, attempt;
    uint32_t has_checkpoint;                   /* 1 = MSG_S_CHECKPOINT follows */
    uint32_t is_file;                          /* 0 = PATH command, nothing follows */
    char     path[MAX_PATH_LEN];               /* file name or command name */
    char     sha[SHA_FIELD_LEN];               /* hash of the binary, "" if none */
} assign_job_t;

/* MSG_S_BINARY: binary_hdr_t, then `size` raw bytes */
typedef struct {
    uint32_t job_id, size;
    char     sha[SHA_FIELD_LEN];
    char     name[MAX_PATH_LEN];
} binary_hdr_t;

/* MSG_S_BINARY_CACHED ("you already have it") and MSG_W_NEED_BINARY
   (worker: "I don't have it, send the file") both carry just this: */
typedef struct { uint32_t job_id; char sha[SHA_FIELD_LEN]; } sha_ref_t;

/* MSG_S_CHECKPOINT and MSG_W_CHECKPOINT: ckpt_hdr_t, then `size` raw bytes */
typedef struct { uint32_t job_id, number, size; } ckpt_hdr_t;

/* MSG_S_KILL_JOB / MSG_S_MIGRATE_JOB */
typedef struct { uint32_t job_id, reason; } kill_job_t;   /* kill_reason_t */

/* ================= worker -> scheduler ================= */
/* per-job numbers carried inside every heartbeat (5D) */
typedef struct {
    uint32_t job_id, ram_mb, page_faults, cpu_time_ms;
} job_telemetry_t;

/* MSG_W_HEARTBEAT: heartbeat_t, then n_jobs x job_telemetry_t */
typedef struct {
    uint32_t cpu_load_pct;                     /* 0..100 */
    uint32_t running_jobs;
    uint32_t n_jobs;                           /* number of telemetry entries */
} heartbeat_t;

/* MSG_W_OUTPUT and MSG_LOG_DATA: output_chunk_t, then `len` bytes of text */
typedef struct { uint32_t job_id, len; } output_chunk_t;

/* MSG_W_JOB_DONE */
typedef struct {
    uint32_t job_id;
    uint32_t final_state;                      /* JOB_COMPLETED / JOB_FAILED / JOB_CANCELLED */
    int32_t  exit_code;                        /* -1 if killed by signal */
    int32_t  term_signal;                      /* 0 if none */
    uint32_t peak_ram_mb;
    char     diagnosis[MAX_REASON_LEN];        /* e.g. "Terminated by signal 11 (SIGSEGV...)" */
} job_done_t;

/* MSG_W_CACHE_REPORT: cache_report_t, then count x SHA_FIELD_LEN chars */
typedef struct { uint32_t count; } cache_report_t;

/* ================= size sanity checks ================= */
_Static_assert(sizeof(assign_job_t) % 4 == 0, "assign_job_t padding");
_Static_assert(sizeof(status_reply_t) % 4 == 0, "status_reply_t padding");
_Static_assert(sizeof(job_done_t) % 4 == 0, "job_done_t padding");
_Static_assert(sizeof(node_info_t) == 9 * 4, "node_info_t padding");



/* ---- UDP discovery ---- */
#define DISCOVERY_REQ_MAGIC  "OSN_DISCOVER"
typedef struct { char magic[16]; uint32_t tcp_port; } discovery_reply_t;
/* ---- helpers (proto.c) ---- */
int read_full(int fd, void *buf, size_t n);          /* 0 ok, -1 error/EOF */
int write_full(int fd, const void *buf, size_t n);   /* 0 ok, -1 error */
int send_msg(int fd, uint32_t type, const void *payload, uint32_t len);
int recv_msg(int fd, msg_hdr_t *hdr, void **payload); /* malloc'd payload, caller frees */
int send_msg2(int fd, uint32_t type,
              const void *a, uint32_t alen,
              const void *b, uint32_t blen);

#define DISCOVERY_REPLY_MAGIC "REPLYING_IP"

/* Non-blocking parse of one message from a byte buffer.
   Returns total bytes consumed (header + payload), 0 if incomplete, -1 if corrupt.
   *payload points inside buf (NULL if len == 0). It may be unaligned, so memcpy
   into a local struct instead of casting. */
int parse_msg(const char *buf, size_t len, msg_hdr_t *hdr, const void **payload);

#endif