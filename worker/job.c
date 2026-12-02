#include <sys/types.h>
#include <sys/socket.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <sys/wait.h>

#include "job.h"
#include "execution.h"
#include "cache.h"
#include "checkpoint.h"
#include "../common/sha1.h"
#include "../common/log.h"

#define RX_INITIAL_CAPACITY   (64 * 1024)
#define RX_MIN_FREE           4096
#define RX_SHRINK_THRESHOLD   (1024 * 1024)
#define RX_LIMIT              (sizeof(msg_hdr_t) + (size_t)MAX_PAYLOAD_BYTES)

/* Most output sent when a job is cancelled (a runaway job could have
 * written far more than the scheduler keeps anyway). */
#define CANCEL_FLUSH_LIMIT    (1024 * 1024)

// --------------------------------------------------
// Job list helpers
// --------------------------------------------------

void free_job(Job *job)
{
    if (!job)
        return;

    if (job->output_fd >= 0)
        close(job->output_fd);

    if (job->argv) {
        for (int i = 0; i < job->argc; i++)
            free(job->argv[i]);

        free(job->argv);
    }

    free(job->executable_path);
    free(job->binary);
    free(job->ckpt_data);
    free(job);
}

Job *find_job(WorkerState *worker, uint32_t job_id)
{
    for (Job *job = worker->jobs; job != NULL; job = job->next) {
        if (job->job_id == job_id)
            return job;
    }

    return NULL;
}

static void add_job(WorkerState *worker, Job *job)
{
    job->next = worker->jobs;
    worker->jobs = job;
    worker->job_count++;
}

void remove_job(WorkerState *worker, Job *job)
{
    Job **link = &worker->jobs;

    while (*link != NULL) {
        if (*link == job) {
            *link = job->next;
            worker->job_count--;
            free_job(job);
            return;
        }

        link = &(*link)->next;
    }
}

void free_all_jobs(WorkerState *worker)
{
    Job *job = worker->jobs;

    while (job != NULL) {
        Job *next = job->next;
        free_job(job);
        job = next;
    }

    worker->jobs = NULL;
    worker->job_count = 0;
}

// --------------------------------------------------
// Message handlers
// --------------------------------------------------

/* Keeps only the final path component so a name can never escape the job dir. */
static void make_exec_name(const char *name, char *out, size_t size)
{
    const char *base = strrchr(name, '/');

    base = base ? base + 1 : name;

    if (*base == '\0' ||
        strcmp(base, ".") == 0 ||
        strcmp(base, "..") == 0 ||
        strcmp(base, "output.log") == 0)
        base = "job_binary";

    snprintf(out, size, "%s", base);
}

static int handle_assign(WorkerState *worker,
                         const void *payload,
                         uint32_t len)
{
    if (len != sizeof(assign_job_t)) {
        log_worker(worker->worker_id,
                   "Invalid job assignment size (%u bytes).", len);
        return -1;
    }

    assign_job_t msg;

    memcpy(&msg, payload, sizeof(msg));

    msg.path[MAX_PATH_LEN - 1] = '\0';
    msg.sha[SHA_FIELD_LEN - 1] = '\0';

    if (find_job(worker, msg.job_id) != NULL) {
        log_worker(worker->worker_id,
                   "Job %u assigned twice; duplicate ignored.",
                   msg.job_id);
        return 0;
    }

    Job *job = calloc(1, sizeof(Job));

    if (!job) {
        log_worker(worker->worker_id,
                   "Memory allocation failed while receiving job.");
        return -1;
    }

    job->job_id      = msg.job_id;
    job->attempt     = msg.attempt;
    job->cores       = msg.cores;
    job->ram_mb      = msg.ram_mb;
    job->gpu         = msg.gpu;
    job->time_sec    = msg.time_sec;
    job->prio        = msg.prio;
    job->preemptible = msg.preemptible;
    job->is_file     = msg.is_file ? 1 : 0;

    memcpy(job->path, msg.path, MAX_PATH_LEN);
    memcpy(job->sha, msg.sha, SHA_FIELD_LEN);

    job->pid = -1;
    job->output_fd = -1;
    job->output_offset = 0;
    job->last_output_check_ms = 0;

    job->executable_path = strdup(job->path);
    job->argv = calloc(2, sizeof(char *));

    if (!job->executable_path || !job->argv) {
        log_worker(worker->worker_id,
                   "Memory allocation failed while preparing job.");
        free_job(job);
        return -1;
    }

    job->argv[0] = strdup(job->path);
    job->argc = 1;

    if (!job->argv[0]) {
        log_worker(worker->worker_id,
                   "Memory allocation failed while preparing job.");
        free_job(job);
        return -1;
    }

    if (job->path[0] == '\0') {
        /* Reported to the scheduler as FAILED by monitor_jobs(). */
        job->status = WJOB_FAILED;
        job->exit_code = -1;
        snprintf(job->diagnosis, sizeof(job->diagnosis),
                 "Invalid job assignment (empty path)");
    }
    else if (msg.has_checkpoint) {
        //the checkpoint comes first, then the binary if there is one
        job->status = WJOB_WAITING_CHECKPOINT;
    }
    else if (job->is_file) {
        job->status = WJOB_WAITING_BINARY;
    }
    else {
        job->status = WJOB_RECEIVED;
    }

    add_job(worker, job);

    log_worker(worker->worker_id,
               "Job %u received (%s, cores=%u, ram=%uMB, gpu=%u, time=%us).",
               job->job_id,
               job->path,
               job->cores,
               job->ram_mb,
               job->gpu,
               job->time_sec);

    if (worker->draining) {
        /* The scheduler stops assigning once it has seen MSG_W_DRAIN, so
         * this job was assigned before that.  The scheduler already
         * counts it as running here, so it is finished, not dropped. */
        log_worker(worker->worker_id,
                   "Job %u arrived while draining (assigned before the "
                   "scheduler saw the drain); it will be run.",
                   job->job_id);
    }

    return 0;
}

//the saved state of a job that starts again, sent before its program
static int handle_checkpoint(WorkerState *worker,
                             const void *payload,
                             uint32_t len)
{
    ckpt_hdr_t hdr;

    if (len < sizeof(hdr)) {
        log_worker(worker->worker_id,
                   "Invalid checkpoint message size (%u bytes).", len);
        return -1;
    }

    memcpy(&hdr, payload, sizeof(hdr));

    if ((uint64_t)len != (uint64_t)sizeof(hdr) + hdr.size) {
        log_worker(worker->worker_id,
                   "Job %u: checkpoint size does not match its message.",
                   hdr.job_id);
        return -1;
    }

    Job *job = find_job(worker, hdr.job_id);

    if (!job || job->status != WJOB_WAITING_CHECKPOINT) {
        log_worker(worker->worker_id,
                   "Unexpected checkpoint for Job %u ignored.", hdr.job_id);
        return 0;
    }

    if (hdr.size > 0) {
        job->ckpt_data = malloc(hdr.size);

        if (!job->ckpt_data) {
            job->status = WJOB_FAILED;
            job->exit_code = -1;
            snprintf(job->diagnosis, sizeof(job->diagnosis),
                     "Out of memory while receiving the checkpoint");
            return 0;
        }

        memcpy(job->ckpt_data,
               (const char *)payload + sizeof(hdr), hdr.size);
    }

    job->ckpt_size = hdr.size;
    job->ckpt_number = hdr.number;
    job->status = job->is_file ? WJOB_WAITING_BINARY : WJOB_RECEIVED;

    log_worker(worker->worker_id,
               "Job %u will resume from checkpoint #%u (%u bytes).",
               job->job_id, hdr.number, hdr.size);

    return 0;
}

static int handle_binary(WorkerState *worker,
                         const void *payload,
                         uint32_t len)
{
    if (len < sizeof(binary_hdr_t)) {
        log_worker(worker->worker_id,
                   "Binary message too short (%u bytes).", len);
        return -1;
    }

    binary_hdr_t hdr;

    memcpy(&hdr, payload, sizeof(hdr));
    hdr.name[MAX_PATH_LEN - 1] = '\0';
    hdr.sha[SHA_FIELD_LEN - 1] = '\0';

    if ((uint64_t)len != (uint64_t)sizeof(hdr) + hdr.size) {
        log_worker(worker->worker_id,
                   "Binary message size mismatch for Job %u.",
                   hdr.job_id);
        return -1;
    }

    Job *job = find_job(worker, hdr.job_id);

    if (!job || job->status != WJOB_WAITING_BINARY) {
        log_worker(worker->worker_id,
                   "Unexpected binary for Job %u ignored.",
                   hdr.job_id);
        return 0;
    }

    unsigned char *copy = malloc(hdr.size > 0 ? hdr.size : 1);

    if (!copy) {
        log_worker(worker->worker_id,
                   "Memory allocation failed for Job %u binary.",
                   job->job_id);

        job->status = WJOB_FAILED;
        job->exit_code = -1;
        snprintf(job->diagnosis, sizeof(job->diagnosis),
                 "Worker ran out of memory receiving the binary");
        return 0;
    }

    memcpy(copy, (const unsigned char *)payload + sizeof(hdr), hdr.size);

    job->binary = copy;
    job->binary_size = hdr.size;

    make_exec_name(hdr.name, job->exec_name, sizeof(job->exec_name));

    //only cache what really matches its hash, otherwise every later job
    //with that hash would run the damaged copy
    char actual[41];

    sha1_hex(copy, hdr.size, actual);

    if (strcmp(actual, hdr.sha) != 0)
        log_worker(worker->worker_id,
                   "Job %u: %s does not match its hash (%.8s... instead "
                   "of %.8s...), not cached.",
                   job->job_id, job->exec_name, actual, hdr.sha);
    //keep a copy so the next job with this program needs no transfer
    else if (cache_store(job->exec_name, hdr.sha, copy, hdr.size) < 0)
        log_worker(worker->worker_id,
                   "Job %u: could not cache %s: %s.",
                   job->job_id, job->exec_name, strerror(errno));
    else if (cache_evict(worker, hdr.sha) > 0)
        cache_send_report(worker);

    job->status = WJOB_RECEIVED;

    log_worker(worker->worker_id,
               "Job %u binary received (%s, %u bytes).",
               job->job_id, job->exec_name, hdr.size);

    return 0;
}

//the scheduler says this worker already has the program
static int handle_cached(WorkerState *worker,
                         const void *payload,
                         uint32_t len)
{
    if (len != sizeof(sha_ref_t)) {
        log_worker(worker->worker_id,
                   "Invalid cached message size (%u bytes).", len);
        return -1;
    }

    sha_ref_t ref;

    memcpy(&ref, payload, sizeof(ref));
    ref.sha[SHA_FIELD_LEN - 1] = '\0';

    Job *job = find_job(worker, ref.job_id);

    if (!job || job->status != WJOB_WAITING_BINARY) {
        log_worker(worker->worker_id,
                   "Unexpected cached message for Job %u ignored.",
                   ref.job_id);
        return 0;
    }

    char path[PATH_MAX];

    if (cache_find(ref.sha, path, sizeof(path)) == 0 &&
        cache_verify(path, ref.sha) < 0) {
        //the content does not match its name (damaged file): drop it
        log_worker(worker->worker_id,
                   "Job %u: cached copy %.8s... is corrupted, removing it.",
                   job->job_id, ref.sha);
        unlink(path);
    }

    if (cache_find(ref.sha, path, sizeof(path)) < 0) {
        //the file is gone: ask for it, the scheduler resends the binary
        log_worker(worker->worker_id,
                   "Job %u: cached copy %.8s... is missing, asking for "
                   "the program.", job->job_id, ref.sha);

        sha_ref_t need;

        memset(&need, 0, sizeof(need));
        need.job_id = job->job_id;
        memcpy(need.sha, ref.sha, SHA_FIELD_LEN);

        return send_msg(worker->scheduler_fd, MSG_W_NEED_BINARY,
                        &need, sizeof(need));
    }

    make_exec_name(job->path, job->exec_name, sizeof(job->exec_name));
    memcpy(job->sha, ref.sha, SHA_FIELD_LEN);

    job->from_cache = 1;
    job->status = WJOB_RECEIVED;

    log_worker(worker->worker_id,
               "Job %u uses the cached program %.8s...",
               job->job_id, job->sha);

    return 0;
}

/* Sends whatever the job wrote to output.log that the periodic output
 * check has not forwarded yet (Section 5B: remainder before the report). */
static int send_remaining_output(WorkerState *worker, Job *job)
{
    if (job->output_fd < 0)
        return 0;

    unsigned char buf[8192];
    size_t sent = 0;

    while (sent < CANCEL_FLUSH_LIMIT)
    {
        ssize_t n = pread(job->output_fd, buf, sizeof(buf),
                          job->output_offset);

        if (n < 0 && errno == EINTR)
            continue;

        if (n <= 0)
            return 0;   /* EOF (or unreadable): nothing more to send */

        output_chunk_t chunk;

        chunk.job_id = job->job_id;
        chunk.len = (uint32_t)n;

        if (send_msg2(worker->scheduler_fd, MSG_W_OUTPUT,
                      &chunk, sizeof(chunk),
                      buf, (uint32_t)n) < 0)
            return -1;

        job->output_offset += n;
        sent += (size_t)n;
    }

    return 0;
}


//SIGKILLs a running job and reaps it, returns 1 if there was a process
static int stop_job(WorkerState *worker, Job *job)
{
    if (job->pid <= 0)
        return 0;

    kill_job_process(job, worker->worker_id);

    //SIGKILL cannot be caught, so this returns promptly.
    //ECHILD means it was already reaped
    pid_t r;

    do {
        r = waitpid(job->pid, NULL, 0);
    } while (r < 0 && errno == EINTR);

    if (r < 0 && errno != ECHILD)
        log_worker(worker->worker_id,
                   "waitpid failed for Job %u: %s.",
                   job->job_id, strerror(errno));

    job->pid = -1;
    return 1;
}

//the scheduler took this job's resources and put it back in the queue
static int handle_preempt(WorkerState *worker, const kill_job_t *msg)
{
    Job *job = find_job(worker, msg->job_id);

    if (!job) {
        log_worker(worker->worker_id,
                   "Preempt for unknown Job %u ignored.", msg->job_id);
        return 0;
    }

    stop_job(worker, job);

    //no final report: preemption is not a result, the job will run again
    int rc = send_remaining_output(worker, job);

    cleanup_job_directory(job);
    remove_job(worker, job);

    log_worker(worker->worker_id,
               "Job %u preempted (killed, it will be queued again).",
               msg->job_id);

    return rc;
}

//how long a job gets to save its progress after SIGTERM
#define MIGRATE_GRACE_MS 2000

//the scheduler wants this job to continue on another worker
static int handle_migrate(WorkerState *worker,
                          const void *payload,
                          uint32_t len)
{
    if (len != sizeof(kill_job_t)) {
        log_worker(worker->worker_id,
                   "Invalid migrate message size (%u bytes).", len);
        return -1;
    }

    kill_job_t msg;

    memcpy(&msg, payload, sizeof(msg));

    Job *job = find_job(worker, msg.job_id);

    if (!job || job->status != WJOB_RUNNING || job->pid <= 0) {
        log_worker(worker->worker_id,
                   "Migrate for Job %u ignored (not running here).",
                   msg.job_id);
        return 0;
    }

    //SIGTERM first so the job can save its progress, SIGKILL if it is
    //still there after the grace period
    if (kill(-job->pid, SIGTERM) < 0)
        kill(job->pid, SIGTERM);

    int exited = 0;

    for (int waited = 0; waited < MIGRATE_GRACE_MS && !exited; waited += 20) {
        pid_t r = waitpid(job->pid, NULL, WNOHANG);

        if (r == job->pid || (r < 0 && errno != EINTR))
            exited = 1;
        else
            usleep(20000);
    }

    if (exited)
        job->pid = -1;
    else
        stop_job(worker, job);

    //the job may have saved one last time while stopping. this goes out
    //before the report, on the same connection, so the scheduler has it
    //by the time it moves the job
    job_done_t done;

    memset(&done, 0, sizeof(done));

    done.job_id = job->job_id;
    done.final_state = JOB_CANCELLED;
    done.exit_code = -1;
    done.term_signal = exited ? SIGTERM : SIGKILL;
    done.peak_ram_mb = job->peak_ram_mb;
    snprintf(done.diagnosis, sizeof(done.diagnosis),
             "Migrated to another worker");

    int rc = 0;

    if (check_checkpoint(worker, job) < 0 ||
        send_remaining_output(worker, job) < 0 ||
        send_msg(worker->scheduler_fd, MSG_W_JOB_DONE,
                 &done, sizeof(done)) < 0) {
        log_worker(worker->worker_id,
                   "Could not report the migration of Job %u.",
                   msg.job_id);
        rc = -1;
    }

    cleanup_job_directory(job);
    remove_job(worker, job);

    log_worker(worker->worker_id,
               "Job %u stopped for migration (%s).", msg.job_id,
               exited ? "after SIGTERM" : "needed SIGKILL");

    return rc;
}

static int handle_cancel(WorkerState *worker,
                         const void *payload,
                         uint32_t len)
{
    if (len != sizeof(kill_job_t)) {
        log_worker(worker->worker_id,
                   "Invalid kill message size (%u bytes).", len);
        return -1;
    }

    kill_job_t msg;

    memcpy(&msg, payload, sizeof(msg));

    if (msg.reason == KILL_PREEMPT)
        return handle_preempt(worker, &msg);

    /* The wall-clock timeout is enforced by the worker itself and must
     * not be reported as a user cancellation. */
    if (msg.reason != KILL_CANCEL) {
        log_worker(worker->worker_id,
                   "Kill reason %u for Job %u is not supported yet; "
                   "ignored.", msg.reason, msg.job_id);
        return 0;
    }

    Job *job = find_job(worker, msg.job_id);

    if (!job) {
        log_worker(worker->worker_id,
                   "Cancel for unknown Job %u ignored.", msg.job_id);
        return 0;
    }

    /* Already finished on its own: monitor_jobs() reports the real
     * result (COMPLETED / FAILED). */
    if (job->status == WJOB_COMPLETED || job->status == WJOB_FAILED) {
        log_worker(worker->worker_id,
                   "Cancel for Job %u ignored (already finished).",
                   msg.job_id);
        return 0;
    }

    /* 1 + 2. SIGKILL the whole process group and reap it. */
    int was_running = stop_job(worker, job);

    uint32_t job_id = job->job_id;
    uint32_t cores  = job->cores;
    uint32_t ram_mb = job->ram_mb;

    job_done_t done;

    memset(&done, 0, sizeof(done));

    done.job_id      = job_id;
    done.final_state = JOB_CANCELLED;
    done.exit_code   = -1;
    done.term_signal = was_running ? SIGKILL : 0;
    done.peak_ram_mb = job->peak_ram_mb;
    snprintf(done.diagnosis, sizeof(done.diagnosis),
             "Cancelled by user request");

    /* 3 + 4. Remaining output, then the final report. */
    int rc = 0;

    if (send_remaining_output(worker, job) < 0 ||
        send_msg(worker->scheduler_fd, MSG_W_JOB_DONE,
                 &done, sizeof(done)) < 0) {
        log_worker(worker->worker_id,
                   "Could not report Job %u as CANCELLED: %s.",
                   job_id, strerror(errno));
        rc = -1;   /* connection is gone; the caller handles that */
    }

    /* 5. Temp dir, output fd, binary and the job entry itself. */
    cleanup_job_directory(job);
    remove_job(worker, job);

    log_worker(worker->worker_id,
               "Job %u CANCELLED (released %u cores, %uMB RAM).",
               job_id, cores, ram_mb);

    return rc;
}

static int dispatch_message(WorkerState *worker,
                            const msg_hdr_t *hdr,
                            const void *payload)
{
    switch (hdr->type) {

    case MSG_S_ASSIGN_JOB:
        return handle_assign(worker, payload, hdr->len);

    case MSG_S_BINARY:
        return handle_binary(worker, payload, hdr->len);

    case MSG_S_KILL_JOB:
        return handle_cancel(worker, payload, hdr->len);

    case MSG_S_BINARY_CACHED:
        return handle_cached(worker, payload, hdr->len);

    case MSG_S_CHECKPOINT:
        return handle_checkpoint(worker, payload, hdr->len);

    case MSG_S_MIGRATE_JOB:
        return handle_migrate(worker, payload, hdr->len);

    default:
        log_worker(worker->worker_id,
                   "Unknown message type %u ignored.", hdr->type);
        return 0;
    }
}

// --------------------------------------------------
// Receive path
// --------------------------------------------------

static int process_messages(WorkerState *worker)
{
    while (worker->rx_used >= sizeof(msg_hdr_t))
    {
        msg_hdr_t hdr;
        const void *payload = NULL;

        int consumed = parse_msg((const char *)worker->rx_buffer,
                                 worker->rx_used,
                                 &hdr,
                                 &payload);

        if (consumed < 0)
        {
            log_worker(worker->worker_id,
                       "Corrupt message received from scheduler.");
            return -1;
        }

        if (consumed == 0)
            return 1;   /* incomplete: wait for more bytes */

        if (dispatch_message(worker, &hdr, payload) < 0)
            return -1;

        worker->rx_used -= (size_t)consumed;

        if (worker->rx_used > 0)
            memmove(worker->rx_buffer,
                    worker->rx_buffer + consumed,
                    worker->rx_used);
    }

    /* Give memory back after a large binary has been consumed. */
    if (worker->rx_used == 0 && worker->rx_cap > RX_SHRINK_THRESHOLD)
    {
        free(worker->rx_buffer);
        worker->rx_buffer = NULL;
        worker->rx_cap = 0;
    }

    return 1;
}

/* Makes sure there is free space to recv() into (and room for the
 * whole message once its header has been seen). */
static int ensure_rx_space(WorkerState *worker)
{
    size_t want = worker->rx_used + RX_MIN_FREE;

    if (worker->rx_used >= sizeof(msg_hdr_t))
    {
        msg_hdr_t hdr;

        memcpy(&hdr, worker->rx_buffer, sizeof(hdr));

        size_t total = sizeof(hdr) + (size_t)hdr.len;

        if (total > want)
            want = total;
    }

    if (want > RX_LIMIT)
        want = RX_LIMIT;

    if (worker->rx_cap < want)
    {
        size_t new_cap = worker->rx_cap ? worker->rx_cap
                                        : RX_INITIAL_CAPACITY;

        while (new_cap < want)
            new_cap *= 2;

        if (new_cap > RX_LIMIT)
            new_cap = RX_LIMIT;

        unsigned char *bigger = realloc(worker->rx_buffer, new_cap);

        if (!bigger)
        {
            log_worker(worker->worker_id,
                       "Memory allocation failed for receive buffer.");
            return -1;
        }

        worker->rx_buffer = bigger;
        worker->rx_cap = new_cap;
    }

    if (worker->rx_cap == worker->rx_used)
    {
        log_worker(worker->worker_id,
                   "Receive buffer full. Cannot accept more data.");
        return -1;
    }

    return 0;
}

int create_job_listener(WorkerState *worker)
{
    while (1)
    {
        if (process_messages(worker) < 0)
            return -1;

        if (ensure_rx_space(worker) < 0)
            return -1;

        ssize_t n = recv(worker->scheduler_fd,
                         worker->rx_buffer + worker->rx_used,
                         worker->rx_cap - worker->rx_used,
                         MSG_DONTWAIT);

        if (n > 0)
        {
            worker->rx_used += (size_t)n;
            continue;
        }

        if (n == 0)
        {
            log_worker(worker->worker_id,
                       "Scheduler closed the connection.");
            return 0;
        }

        if (errno == EINTR)
            continue;

        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return 1;

        log_worker(worker->worker_id,
                   "Socket receive failed: %s.", strerror(errno));

        return -1;
    }
}