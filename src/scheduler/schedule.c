#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "common/common.h"
#include "common/net.h"
#include "conn.h"
#include "jobs.h"
#include "schedule.h"
#include "logs.h"
#include "deps.h"
#include "preempt.h"
#include "common/sha1.h"
#include "quota.h"

#define SUSPECT_MS 2500    /* ~1 missed heartbeat (2 s) plus jitter margin */
#define DEAD_MS    6000    /* ~3 missed heartbeats */

int sched_use_priority = 0;

static job_t   *order[MAX_JOBS];
static long long pass_now;

static worker_t *worker_find(uint32_t id)
{
    for (int i = 0; i < nworkers; i++)
        if (workers[i].id == id) return &workers[i];
    return NULL;
}

static uint32_t eff_prio(const job_t *j)
{
    long long waited = (pass_now - j->queued_ms) / 10000;   /* every 10 s = 1 level */
    long long p = (long long)j->prio - waited;
    return p < 1 ? 1 : (uint32_t)p;
}

/* Logs each time a waiting job moves up one priority level (every 10 s in the queue). */
static void log_aging(job_t **jobs_in_queue, size_t n)
{
    for (size_t k = 0; k < n; k++) {
        job_t *j = jobs_in_queue[k];
        if (j->aged_epoch_ms != j->queued_ms) {
            j->aged_epoch_ms = j->queued_ms;
            j->aged_levels = 0;
        }
        long long levels = (pass_now - j->queued_ms) / 10000;
        long long max_levels = (long long)j->prio - 1;       /* priority never goes below 1 */
        if (levels > max_levels) levels = max_levels;
        if (levels <= j->aged_levels) continue;
        log_line("[SCHEDULER]", "Job %u aged: priority %lld -> %lld (waited %llds)", j->id,
                 (long long)j->prio - j->aged_levels, (long long)j->prio - levels,
                 (pass_now - j->queued_ms) / 1000);
        j->aged_levels = levels;
    }
}

static int cmp_fifo(const void *a, const void *b)
{
    const job_t *x = *(job_t *const *)a, *y = *(job_t *const *)b;
    return (x->id > y->id) - (x->id < y->id);
}

static int cmp_prio(const void *a, const void *b)
{
    const job_t *x = *(job_t *const *)a, *y = *(job_t *const *)b;
    uint32_t px = eff_prio(x), py = eff_prio(y);
    if (px != py) return px < py ? -1 : 1;
    return cmp_fifo(a, b);                                  /* older first */
}

/* ---------- per-worker cache bookkeeping ---------- */

static int worker_has(const worker_t *w, const char *sha)
{
    for (uint32_t i = 0; i < w->nhashes; i++)
        if (!strcmp(w->hashes[i], sha)) return 1;
    return 0;
}

static void worker_add_hash(worker_t *w, const char *sha)
{
    if (worker_has(w, sha)) return;
    if (w->nhashes == MAX_HASHES) {                         /* drop the oldest */
        memmove(w->hashes[0], w->hashes[1], (MAX_HASHES - 1) * sizeof w->hashes[0]);
        w->nhashes--;
    }
    safe_strcpy(w->hashes[w->nhashes++], SHA_FIELD_LEN, sha);
}

static void worker_drop_hash(worker_t *w, const char *sha)
{
    for (uint32_t i = 0; i < w->nhashes; i++)
        if (!strcmp(w->hashes[i], sha)) {
            memmove(w->hashes[i], w->hashes[i + 1],
                    (w->nhashes - i - 1) * sizeof w->hashes[0]);
            w->nhashes--;
            return;
        }
}

/* hash j's binary if it is a readable file; rehash only when the file changed */
static int ensure_hash(job_t *j)
{
    struct stat st;
    if (!strchr(j->path, '/') || stat(j->path, &st) != 0 || !S_ISREG(st.st_mode)) {
        j->sha[0] = '\0';
        return 0;
    }
    if (j->sha[0] && j->bin_mtime == (long long)st.st_mtime &&
        j->bin_size == (long long)st.st_size)
        return 1;
    size_t sz;
    char *data = read_file(j->path, &sz);
    if (!data) {
        j->sha[0] = '\0';
        return 0;
    }
    char hex[41];
    sha1_hex(data, sz, hex);
    free(data);
    safe_strcpy(j->sha, sizeof j->sha, hex);
    j->bin_mtime = (long long)st.st_mtime;
    j->bin_size = (long long)st.st_size;
    return 1;
}

/* ---------- choosing a worker ---------- */

static int qualifies(const worker_t *w, const job_t *j)
{
    return w->state == WORKER_ALIVE &&
           w->cores_free >= j->cores && w->ram_free >= j->ram_mb &&
           w->gpu_free >= j->gpu;
}

/* idle > binary cached > lower CPU load > fewer running jobs */
static int better(const worker_t *a, const worker_t *b, const job_t *j)
{
    int ia = a->running_jobs == 0, ib = b->running_jobs == 0;
    if (ia != ib) return ia;
    if (j->sha[0]) {
        int ca = worker_has(a, j->sha), cb = worker_has(b, j->sha);
        if (ca != cb) return ca;
    }
    if (a->cpu_load != b->cpu_load) return a->cpu_load < b->cpu_load;
    return a->running_jobs < b->running_jobs;
}

static void log_choice(const job_t *j, const worker_t *w, const worker_t *o)
{
    int iw = w->running_jobs == 0, io = o->running_jobs == 0;
    if (iw != io)
        log_line("[SCHEDULER]", "Job %u -> Worker %u (chosen over %u: idle vs busy)",
                 j->id, w->id, o->id);
    else if (j->sha[0] && worker_has(w, j->sha) != worker_has(o, j->sha))
        log_line("[SCHEDULER]",
                 "Job %u -> Worker %u (chosen over %u: binary cached vs not cached, both %s)",
                 j->id, w->id, o->id, iw ? "idle" : "busy");
    else
        log_line("[SCHEDULER]", "Job %u -> Worker %u (chosen over %u: CPU %u%% vs %u%%)",
                 j->id, w->id, o->id, w->cpu_load, o->cpu_load);
}

/* ---------- sending work to a worker ---------- */

static void send_binary(job_t *j, worker_t *w, const char *data, size_t sz, const char *sha)
{
    const char *base = strrchr(j->path, '/');
    binary_hdr_t b;
    memset(&b, 0, sizeof b);
    b.job_id = j->id;
    b.size = (uint32_t)sz;
    safe_strcpy(b.sha, sizeof b.sha, sha);
    safe_strcpy(b.name, sizeof b.name, base ? base + 1 : j->path);
    conn_queue(w->conn_idx, MSG_S_BINARY, &b, sizeof b, data, (uint32_t)sz);
    worker_add_hash(w, sha);
    log_line("[SCHEDULER]", "Job %u: sent %s (%zu bytes, sha1 %.8s...) -> Worker %u",
             j->id, j->path, sz, sha, w->id);
}

static void send_assignment(job_t *j, worker_t *w)
{
    assign_job_t a;
    memset(&a, 0, sizeof a);
    a.job_id = j->id; a.cores = j->cores; a.ram_mb = j->ram_mb; a.gpu = j->gpu;
    a.time_sec = j->time_sec; a.prio = j->prio;
    a.preemptible = j->preemptible; a.attempt = j->attempt;
    safe_strcpy(a.path, sizeof a.path, j->path);
    a.has_checkpoint = j->ckpt_number > 0;

    char *data = NULL;
    size_t sz = 0;
    char sha[41] = "";
    if (strchr(j->path, '/'))                   /* bare names are PATH commands: no transfer */
        data = read_file(j->path, &sz);
    if (data) {
        sha1_hex(data, sz, sha);                /* hash the bytes we actually send */
        safe_strcpy(j->sha, sizeof j->sha, sha);
    }
    a.is_file = data != NULL;                   /* unreadable path -> run by path */
    safe_strcpy(a.sha, sizeof a.sha, sha);

    conn_queue(w->conn_idx, MSG_S_ASSIGN_JOB, &a, sizeof a, NULL, 0);

    //a job that ran before carries on from its last checkpoint. it must
    //arrive after the assignment and before the binary
    if (a.has_checkpoint) {
        ckpt_hdr_t c = { j->id, j->ckpt_number, j->ckpt_size };
        conn_queue(w->conn_idx, MSG_S_CHECKPOINT, &c, sizeof c,
                   j->ckpt, j->ckpt_size);
        log_line("[SCHEDULER]", "Job %u: sending checkpoint #%u (%u bytes) to Worker %u",
                 j->id, j->ckpt_number, j->ckpt_size, w->id);
    }

    if (!data) return;

    if (worker_has(w, sha)) {
        sha_ref_t r;
        memset(&r, 0, sizeof r);
        r.job_id = j->id;
        safe_strcpy(r.sha, sizeof r.sha, sha);
        conn_queue(w->conn_idx, MSG_S_BINARY_CACHED, &r, sizeof r, NULL, 0);
        log_line("[SCHEDULER]", "Job %u: %s already cached (sha1 %.8s...) on Worker %u, not sending",
                 j->id, j->path, sha, w->id);
    } else {
        send_binary(j, w, data, sz, sha);
    }
    free(data);
}

static void start_job(job_t *j, worker_t *w)
{
    w->cores_free -= j->cores; 
    w->ram_free -= j->ram_mb; 
    w->gpu_free -= j->gpu;
    w->running_jobs++;
    j->worker_id = w->id;
    j->attempt++;
    
    job_set_state(j, JOB_RUNNING, NULL);
    j->migrated_from = 0;
    send_assignment(j, w);
    if (j->attempt > 1)
        job_event(j, "Job %u (attempt %u) RUNNING on Worker %u.", j->id, j->attempt, w->id);
    else
        job_event(j, "Job %u RUNNING on Worker %u.", j->id, w->id);
    j->quota_logged = 0;
}

void schedule_pass(void)
{
    pass_now = now_ms();
    size_t n = 0;
    for (uint32_t i = 0; i + 1 < next_job_id; i++)          /* 1. QUEUED jobs only */
        if (jobs[i].state == JOB_QUEUED) order[n++] = &jobs[i];
    if (n == 0) return;
    if (sched_use_priority) log_aging(order, n);
    qsort(order, n, sizeof order[0], sched_use_priority ? cmp_prio : cmp_fifo);

    for (size_t k = 0; k < n; k++) 
    {
        job_t *j = order[k];
        if (preempt_hold_active(j)) continue;

        if (quota_should_skip(j, order, n)) continue;   /* hold -> quota -> match */
        
        ensure_hash(j);                                     /* needed for the cached tiebreak */
        worker_t *best = NULL, *second = NULL;
        int nq = 0;

        //a job that was just migrated avoids the worker it left, unless
        //no other worker qualifies
        uint32_t avoid = j->migrated_from;
        if (avoid) {
            int other = 0;
            for (int i = 0; i < nworkers; i++)
                if (workers[i].id != avoid && qualifies(&workers[i], j))
                    other = 1;
            if (!other) avoid = 0;
        }

        for (int i = 0; i < nworkers; i++) 
        {                /* 2. match */
            worker_t *w = &workers[i];
            if (!qualifies(w, j) || w->id == avoid) continue;
            nq++;
            if (!best || better(w, best, j)) 
            {
                second = best;
                best = w;
            } 
            else if (!second || better(w, second, j)) 
            {
                second = w;
            }
        }
        int preempted = 0;
        if (!best && j->prio == 1) {
            best = preempt_for(j);
            preempted = best != NULL;
        }
        if (!best) 
        {                                        /* 4. no match */
            if (sched_use_priority) continue;
            break;                                          /* FIFO: oldest blocks the rest */
        }
        if (preempted)
            log_line("[SCHEDULER]", "Job %u -> Worker %u (after preemption)", j->id, best->id);
        else if (nq > 1)                                    /* 3. choose, and log why */
            log_choice(j, best, second);
        else
            log_line("[SCHEDULER]", "Job %u -> Worker %u (only qualifying worker)",
                     j->id, best->id);
        start_job(j, best);
    }
}

void sched_job_done(int idx, const msg_hdr_t *h, const void *p)
{
    conn_t *c = &conns[idx];
    if (c->type != CONN_WORKER || h->len != sizeof(job_done_t)) 
    {
        conn_close(idx, "bad job-done message");
        return;
    }
    job_done_t d;
    memcpy(&d, p, sizeof d);
    d.diagnosis[MAX_REASON_LEN - 1] = '\0';
    worker_t *w = worker_find(c->worker_id);
    job_t *j = job_find(d.job_id);
    if (!w || !j || j->state != JOB_RUNNING || j->worker_id != w->id) {
        log_line("[SCHEDULER]", "Ignoring stale result for Job %u", d.job_id);
        return;
    }
    w->cores_free += j->cores; w->ram_free += j->ram_mb; w->gpu_free += j->gpu;
    if (w->running_jobs) w->running_jobs--;
    j->peak_ram_mb = d.peak_ram_mb;
    safe_strcpy(j->reason, sizeof j->reason, d.diagnosis);

    //a migrated job goes back in the queue. it is not a fault, so the
    //attempt is not used, like in preemption
    int moved = j->migrating && !j->cancel_by[0];
    j->migrating = 0;

    if (moved) {
        if (j->attempt) j->attempt--;
        j->reason[0] = '\0';
        j->queued_ms = now_ms();
        uint32_t from = j->worker_id;
        j->migrated_from = from;
        j->worker_id = 0;
        job_set_state(j, JOB_QUEUED, "migrated");
        if (j->ckpt_number)
            job_event(j, "Job %u stopped on Worker %u and moved back to QUEUED; it resumes from checkpoint #%u.",
                      j->id, from, j->ckpt_number);
        else
            job_event(j, "Job %u stopped on Worker %u and moved back to QUEUED; it has no checkpoint and starts over.",
                      j->id, from);
        schedule_pass();
        return;
    }

    if (j->cancel_by[0]) 
    {
        job_set_state(j, JOB_CANCELLED, NULL);
        job_event(j, "Job %u RUNNING -> CANCELLED (requested by %s).", j->id, j->cancel_by);
    } 
    else if (d.final_state == JOB_COMPLETED) 
    {
        job_set_state(j, JOB_COMPLETED, NULL);
        job_event(j, "Job %u COMPLETED successfully.", j->id);
    } else 
    {
        job_set_state(j, JOB_FAILED, d.diagnosis);
        job_event(j, "Job %u FAILED. Reason: %s.", j->id, d.diagnosis);
        log_line("[ERROR]", "Job %u Failed. Diagnosis: %s.", j->id, d.diagnosis);
    }
    logs_job_finished(j);
    deps_on_job_final(j);
    schedule_pass();
}

/* ---------- caching messages from workers ---------- */

void sched_need_binary(int idx, const msg_hdr_t *h, const void *p)
{
    conn_t *c = &conns[idx];
    if (c->type != CONN_WORKER || h->len != sizeof(sha_ref_t)) 
    {
        conn_close(idx, "bad need-binary");
        return;
    }
    sha_ref_t r;
    memcpy(&r, p, sizeof r);
    r.sha[SHA_FIELD_LEN - 1] = '\0';
    worker_t *w = worker_find(c->worker_id);
    job_t *j = job_find(r.job_id);
    if (!w || !j || j->state != JOB_RUNNING || j->worker_id != w->id) return;

    worker_drop_hash(w, r.sha);                 /* the worker no longer has it */
    size_t sz;
    char *data = j->path[0] ? read_file(j->path, &sz) : NULL;
    if (!data) 
    {
        log_line("[SCHEDULER]", "Job %u: cannot re-read %s for Worker %u",
                 j->id, j->path, w->id);
        return;
    }
    char sha[41];
    sha1_hex(data, sz, sha);
    log_line("[SCHEDULER]", "Worker %u lost cached %.8s..., resending for Job %u (no attempt used)",
             w->id, r.sha, j->id);
    send_binary(j, w, data, sz, sha);           /* attempt counter is not touched */
    free(data);
}

void sched_cache_report(int idx, const msg_hdr_t *h, const void *p)
{
    conn_t *c = &conns[idx];
    if (c->type != CONN_WORKER || 
        h->len < sizeof(cache_report_t)) return;
    cache_report_t r;
    memcpy(&r, p, sizeof r);
    if (r.count > MAX_HASHES || 
        h->len != sizeof r + r.count * SHA_FIELD_LEN) 
    {
        conn_close(idx, "bad cache report");
        return;
    }
    worker_t *w = worker_find(c->worker_id);
    if (!w) return;
    w->nhashes = 0;                             /* the report replaces our belief */
    const char *e = (const char *)p + sizeof r;
    for (uint32_t i = 0; i < r.count; i++) {
        char sha[SHA_FIELD_LEN];
        memcpy(sha, e + i * SHA_FIELD_LEN, SHA_FIELD_LEN);
        sha[SHA_FIELD_LEN - 1] = '\0';
        worker_add_hash(w, sha);
    }
    log_line("[SCHEDULER]", "Worker %u cache report: %u program(s)", w->id, r.count);
}

/* ---------- failures, heartbeats, drain, cancel ---------- */

/* one warning per owner connection, not one per job */
static void warn_owners(const worker_t *w, const char *what)
{
    char seen[MAX_CONNS] = {0};
    for (uint32_t i = 0; i + 1 < next_job_id; i++) 
    {
        job_t *j = &jobs[i];
        if (j->state != JOB_RUNNING || j->worker_id != w->id || j->conn_idx < 0) continue;
        if (seen[j->conn_idx]++) continue;
        job_event(j, "WARNING: Worker %u %s.", w->id, what);
    }
}

void sched_worker_dead(worker_t *w, const char *why, int close_conn)
{
    if (w->state == WORKER_DEAD) return;
    w->state = WORKER_DEAD;
    log_line("[SCHEDULER]", "Worker %u -> DEAD (%s)", w->id, why);
    warn_owners(w, "DEAD");

    long long now = now_ms();
    for (uint32_t i = 0; i + 1 < next_job_id; i++) {
        job_t *j = &jobs[i];
        if (j->state != JOB_RUNNING || j->worker_id != w->id) continue;
        j->worker_id = 0;
        j->migrating = 0;
        if (j->cancel_by[0]) 
        {                       /* it was being cancelled anyway */
            job_set_state(j, JOB_CANCELLED, "worker died");
            job_event(j, "Job %u RUNNING -> CANCELLED (requested by %s).", j->id, j->cancel_by);
            logs_job_finished(j);
            continue;
        }
        if (j->attempt >= MAX_JOB_ATTEMPTS) 
        {
            job_set_state(j, JOB_LOST, NULL);
            safe_strcpy(j->reason, sizeof j->reason, "Retry limit reached after worker failures");
            job_set_state(j, JOB_FAILED_PERMANENT, "retry limit reached");
            job_event(j, "Job %u FAILED_PERMANENT after %u attempts.", j->id, j->attempt);
            logs_job_finished(j);
        } 
        else 
        {
            /* one line for the whole move, as in the document: RUNNING -> LOST -> QUEUED */
            j->state = JOB_QUEUED;                   /* requeues never hit the 1024 limit */
            log_line("[SCHEDULER]", "Job %u RUNNING -> LOST -> QUEUED", j->id);
            j->queued_ms = now;
            job_event(j, "Job %u (attempt %u) moved back to QUEUED.", j->id, j->attempt);
        }
    }
    deps_on_job_final(NULL);
    w->cores_free = w->cores_total;
    w->ram_free = w->ram_total;
    w->gpu_free = w->gpu_total;
    w->running_jobs = 0;

    if (close_conn) conn_close(w->conn_idx, "worker dead");
    schedule_pass();
}

void sched_worker_lost(uint32_t id)
{
    worker_t *w = worker_find(id);
    if (!w || w->state == WORKER_DEAD) return;
    if (w->state == WORKER_DRAINING && w->running_jobs == 0) {   /* clean exit, not a failure */
        w->state = WORKER_DEAD;
        log_line("[SCHEDULER]", "Worker %u DRAINING -> DEAD (drain complete, disconnected)", id);
        return;
    }
    if (w->state == WORKER_ALIVE) {               /* every worker passes through SUSPECTED on its way to DEAD */
        w->state = WORKER_SUSPECTED;
        log_line("[SCHEDULER]", "Worker %u -> SUSPECTED (connection lost)", w->id);
        warn_owners(w, "SUSPECTED (connection lost)");
    }
    sched_worker_dead(w, "connection lost", 0);   /* socket is already closing */
}

void sched_check_workers(void)
{
    long long now = now_ms();
    for (int i = 0; i < nworkers; i++) 
    {
        worker_t *w = &workers[i];
        if (w->state == WORKER_DEAD) continue;
        long long silent = now - w->last_hb_ms;
        if (silent >= DEAD_MS) 
        {
            sched_worker_dead(w, "3 missed heartbeats", 1);
        } 
        else if (silent >= SUSPECT_MS && w->state == WORKER_ALIVE) {
            w->state = WORKER_SUSPECTED;
            log_line("[SCHEDULER]", "Worker %u -> SUSPECTED (missed heartbeat)", w->id);
            warn_owners(w, "SUSPECTED (missed heartbeat)");
        }
    }
}

void sched_heartbeat(int idx, const msg_hdr_t *h, const void *p)
{
    conn_t *c = &conns[idx];
    if (c->type != CONN_WORKER || h->len < sizeof(heartbeat_t)) return;
    worker_t *w = worker_find(c->worker_id);
    if (!w || w->state == WORKER_DEAD) return;
    heartbeat_t hb;
    memcpy(&hb, p, sizeof hb);
    if (hb.n_jobs > MAX_TELEMETRY ||
        h->len != sizeof hb + hb.n_jobs * sizeof(job_telemetry_t)) {
        conn_close(idx, "bad heartbeat size");
        return;
    }
    w->cpu_load = hb.cpu_load_pct > 100 ? 100 : hb.cpu_load_pct;
    w->last_hb_ms = now_ms();
    w->missed = 0;
    if (w->state == WORKER_SUSPECTED) {
        w->state = WORKER_ALIVE;
        log_line("[SCHEDULER]", "Worker %u SUSPECTED -> ALIVE (heartbeat received)", w->id);
    }
    const char *t = (const char *)p + sizeof hb;
    for (uint32_t k = 0; k < hb.n_jobs; k++) {
        job_telemetry_t jt;
        memcpy(&jt, t + k * sizeof jt, sizeof jt);
        job_t *j = job_find(jt.job_id);
        if (!j || j->state != JOB_RUNNING || j->worker_id != w->id) continue;
        j->cur_ram_mb = jt.ram_mb;
        j->page_faults = jt.page_faults;
        j->cpu_time_ms = jt.cpu_time_ms;
        if (jt.ram_mb > j->peak_ram_mb) j->peak_ram_mb = jt.ram_mb;
    }
    schedule_pass();
}

void sched_drain(int idx)
{
    conn_t *c = &conns[idx];
    if (c->type != CONN_WORKER) return;
    worker_t *w = worker_find(c->worker_id);
    if (!w || w->state == WORKER_DEAD || w->state == WORKER_DRAINING) return;
    log_line("[SCHEDULER]", "Worker %u %s -> DRAINING (requested by worker)",
             w->id, worker_state_str(w->state));
    w->state = WORKER_DRAINING;
}

void sched_cancel(int idx, const msg_hdr_t *h, const void *p)
{
    conn_t *c = &conns[idx];
    if (c->type != CONN_CLIENT || h->len != sizeof(id_req_t)) {
        conn_close(idx, "bad cancel");
        return;
    }
    id_req_t q;
    memcpy(&q, p, sizeof q);
    simple_reply_t r;
    memset(&r, 0, sizeof r);
    job_t *j = job_find(q.id);

    if (!j) {
        snprintf(r.msg, sizeof r.msg, "No such job: %u", q.id);
    } else if (j->state == JOB_QUEUED || j->state == JOB_WAITING) {
        const char *old = job_state_str(j->state);
        job_set_state(j, JOB_CANCELLED, NULL);
        log_line("[SCHEDULER]", "Job %u cancelled by %s", j->id, c->username);
        job_event(j, "Job %u %s -> CANCELLED (requested by %s).", j->id, old, c->username);
        logs_job_finished(j);
        deps_on_job_final(j);
        r.ok = 1;
        snprintf(r.msg, sizeof r.msg, "Job %u cancelled", j->id);
    } else if (j->state == JOB_RUNNING) {
        worker_t *w = worker_find(j->worker_id);
        if (j->cancel_by[0]) {
            snprintf(r.msg, sizeof r.msg, "Job %u is already being cancelled", j->id);
        } else if (!w || w->state == WORKER_DEAD) {
            snprintf(r.msg, sizeof r.msg, "Job %u's worker is unavailable", j->id);
        } else {
            safe_strcpy(j->cancel_by, sizeof j->cancel_by, c->username);
            kill_job_t k = { j->id, KILL_CANCEL };
            conn_queue(w->conn_idx, MSG_S_KILL_JOB, &k, sizeof k, NULL, 0);
            log_line("[SCHEDULER]", "Job %u RUNNING -> CANCELLED (kill sent, requested by %s)",
                     j->id, c->username);
            r.ok = 1;
            snprintf(r.msg, sizeof r.msg, "Cancel sent for Job %u", j->id);
        }
    } 
    else 
    {
        snprintf(r.msg, sizeof r.msg, "Job %u already %s", j->id, job_state_str(j->state));
    }
    conn_queue(idx, MSG_SIMPLE_REPLY, &r, sizeof r, NULL, 0);
}