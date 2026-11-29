#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "common.h"
#include "net.h"
#include "conn.h"
#include "jobs.h"
#include "schedule.h"
#include "logs.h"
#include "deps.h"
#include "preempt.h"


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

static int qualifies(const worker_t *w, const job_t *j) {
    return w->state == WORKER_ALIVE &&
           w->cores_free >= j->cores && w->ram_free >= j->ram_mb &&
           w->gpu_free >= j->gpu;
}

/* better = less busy; tie -> fewer running jobs */
static int better(const worker_t *a, const worker_t *b) {
    if (a->cpu_load != b->cpu_load) return a->cpu_load < b->cpu_load;
    return a->running_jobs < b->running_jobs;
}

static void send_assignment(job_t *j, worker_t *w)
 {
    assign_job_t a;
    memset(&a, 0, sizeof a);
    a.job_id = j->id; a.cores = j->cores; a.ram_mb = j->ram_mb; a.gpu = j->gpu;
    a.time_sec = j->time_sec; a.prio = j->prio;
    a.preemptible = j->preemptible; a.attempt = j->attempt;
    safe_strcpy(a.path, sizeof a.path, j->path);

    char *data = NULL; size_t sz = 0;
    if (strchr(j->path, '/'))                   /* bare names are PATH commands: no transfer */
        data = read_file(j->path, &sz);
    a.is_file = data != NULL;                   /* unreadable path -> run by path, no transfer */

    conn_queue(w->conn_idx, MSG_S_ASSIGN_JOB, &a, sizeof a, NULL, 0);
    if (data) {
        const char *base = strrchr(j->path, '/');
        binary_hdr_t b;
        memset(&b, 0, sizeof b);
        b.job_id = j->id; b.size = (uint32_t)sz;
        safe_strcpy(b.name, sizeof b.name, base ? base + 1 : j->path);
        /* b.sha stays empty until caching (Milestone 3) */
        conn_queue(w->conn_idx, MSG_S_BINARY, &b, sizeof b, data, (uint32_t)sz);
        log_line("SCHEDULER", "Job %u: sent %s (%zu bytes) -> Worker %u",
                 j->id, j->path, sz, w->id);
        free(data);
    }
}

static void start_job(job_t *j, worker_t *w) 
{
    w->cores_free -= j->cores; w->ram_free -= j->ram_mb; w->gpu_free -= j->gpu;
    w->running_jobs++;
    j->worker_id = w->id;
    j->attempt++;
    job_set_state(j, JOB_RUNNING, NULL);
    send_assignment(j, w);
    job_event(j, "Job %u RUNNING on Worker %u.", j->id, w->id);
}

void schedule_pass(void) 
{
    pass_now = now_ms();
    size_t n = 0;
    for (uint32_t i = 0; i + 1 < next_job_id; i++)          /* 1. QUEUED jobs only */
        if (jobs[i].state == JOB_QUEUED) order[n++] = &jobs[i];
    if (n == 0) return;
    qsort(order, n, sizeof order[0], sched_use_priority ? cmp_prio : cmp_fifo);

    for (size_t k = 0; k < n; k++) 
    {
        job_t *j = order[k];
        if (preempt_hold_active(j)) continue;  
        worker_t *best = NULL, *second = NULL;

        int nq = 0;
        for (int i = 0; i < nworkers; i++) {                /* 2. match */
            worker_t *w = &workers[i];
            if (!qualifies(w, j)) continue;
            nq++;
            if (!best || better(w, best)) 
            { 
                second = best; best = w; 
            }
            else if (!second || better(w, second)) second = w;
        }
        int preempted = 0;
        if(!best && j->prio==1)
        {
            best= preempt_for(j);
            preempted = best!= NULL;
        }
        if (!best) {                                        /* 4. no match */
            if (sched_use_priority) continue;
            break;                                          /* FIFO: oldest blocks the rest */
        }
        if (preempted)
            log_line("SCHEDULER", "Job %u -> Worker %u (after preemption)", j->id, best->id);
        else if (nq > 1)                                         /* 3. choose, and log why */
            log_line("SCHEDULER", "Job %u -> Worker %u (chosen over %u: CPU %u%% vs %u%%)",
                     j->id, best->id, second->id, best->cpu_load, second->cpu_load);
        else
            log_line("SCHEDULER", "Job %u -> Worker %u (only qualifying worker)",
                     j->id, best->id);
        start_job(j, best);
    }
}

void sched_job_done(int idx, const msg_hdr_t *h, const void *p) {
    conn_t *c = &conns[idx];
    if (c->type != CONN_WORKER || h->len != sizeof(job_done_t)) {
        conn_close(idx, "bad job-done message");
        return;
    }
    job_done_t d; memcpy(&d, p, sizeof d);
    d.diagnosis[MAX_REASON_LEN - 1] = '\0';
    worker_t *w = worker_find(c->worker_id);
    job_t *j = job_find(d.job_id);
    if (!w || !j || j->state != JOB_RUNNING || j->worker_id != w->id) {
        log_line("SCHEDULER", "Ignoring stale result for Job %u", d.job_id);
        return;
    }
    w->cores_free += j->cores; w->ram_free += j->ram_mb; w->gpu_free += j->gpu;
    if (w->running_jobs) w->running_jobs--;
    j->peak_ram_mb = d.peak_ram_mb;
    safe_strcpy(j->reason, sizeof j->reason, d.diagnosis);

    if (j->cancel_by[0]) {
        job_set_state(j, JOB_CANCELLED, NULL);
        job_event(j, "Job %u RUNNING -> CANCELLED (requested by %s).", j->id, j->cancel_by);
    } else if (d.final_state == JOB_COMPLETED) {
        job_set_state(j, JOB_COMPLETED, NULL);
        job_event(j, "Job %u COMPLETED successfully.", j->id);
    } else {
        job_set_state(j, JOB_FAILED, d.diagnosis);
        job_event(j, "Job %u FAILED. Reason: %s", j->id, d.diagnosis);
    }
    logs_job_finished(j);   
    deps_on_job_final(j);
    schedule_pass();
}

/* one warning per owner connection, not one per job */
static void warn_owners(const worker_t *w, const char *what) {
    char seen[MAX_CONNS] = {0};
    for (uint32_t i = 0; i + 1 < next_job_id; i++) {
        job_t *j = &jobs[i];
        if (j->state != JOB_RUNNING || j->worker_id != w->id || j->conn_idx < 0) continue;
        if (seen[j->conn_idx]++) continue;
        job_event(j, "WARNING: Worker %u %s.", w->id, what);
    }
}

void sched_worker_dead(worker_t *w, const char *why, int close_conn) {
    if (w->state == WORKER_DEAD) return;
    w->state = WORKER_DEAD;
    log_line("SCHEDULER", "Worker %u -> DEAD (%s)", w->id, why);
    warn_owners(w, "DEAD");

    long long now = now_ms();
    for (uint32_t i = 0; i + 1 < next_job_id; i++)
     {
        job_t *j = &jobs[i];
        if (j->state != JOB_RUNNING || j->worker_id != w->id) continue;
        j->worker_id = 0;
        if (j->cancel_by[0]) {                       /* it was being cancelled anyway */
            job_set_state(j, JOB_CANCELLED, "worker died");
            job_event(j, "Job %u RUNNING -> CANCELLED (requested by %s).", j->id, j->cancel_by);
            logs_job_finished(j);
            continue;
        }
        job_set_state(j, JOB_LOST, NULL);
        if (j->attempt >= MAX_JOB_ATTEMPTS)
        {
            safe_strcpy(j->reason, sizeof j->reason, "Retry limit reached after worker failures");
            job_set_state(j, JOB_FAILED_PERMANENT, "retry limit reached");
            job_event(j, "Job %u FAILED_PERMANENT after %u attempts.", j->id, j->attempt);
            logs_job_finished(j);
        } else {
            job_set_state(j, JOB_QUEUED, NULL);      /* requeues never hit the 1024 limit */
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
        log_line("SCHEDULER", "Worker %u DRAINING -> DEAD (drain complete, disconnected)", id);
        return;
    }
    sched_worker_dead(w, "connection lost", 0);   /* socket is already closing */
}

void sched_check_workers(void)
 {
    long long now = now_ms();
    for (int i = 0; i < nworkers; i++) {
        worker_t *w = &workers[i];
        if (w->state == WORKER_DEAD) continue;
        long long silent = now - w->last_hb_ms;
        if (silent >= DEAD_MS)
        {
            sched_worker_dead(w, "3 missed heartbeats", 1);
        } 
        else if (silent >= SUSPECT_MS && w->state == WORKER_ALIVE)
         {
            w->state = WORKER_SUSPECTED;
            log_line("SCHEDULER", "Worker %u -> SUSPECTED (missed heartbeat)", w->id);
            warn_owners(w, "SUSPECTED (missed heartbeat)");
        }
    }
}

void sched_heartbeat(int idx, const msg_hdr_t *h, const void *p) {
    conn_t *c = &conns[idx];
    if (c->type != CONN_WORKER || h->len < sizeof(heartbeat_t)) return;
    worker_t *w = worker_find(c->worker_id);
    if (!w || w->state == WORKER_DEAD) return;
    heartbeat_t hb; memcpy(&hb, p, sizeof hb);
    if (hb.n_jobs > MAX_TELEMETRY ||
        h->len != sizeof hb + hb.n_jobs * sizeof(job_telemetry_t)) {
        conn_close(idx, "bad heartbeat size");
        return;
    }
    w->cpu_load = hb.cpu_load_pct > 100 ? 100 : hb.cpu_load_pct;
    w->last_hb_ms = now_ms();
    w->missed = 0;
    if (w->state == WORKER_SUSPECTED) 
    {
        w->state = WORKER_ALIVE;
        log_line("SCHEDULER", "Worker %u SUSPECTED -> ALIVE (heartbeat received)", w->id);
    }
    const char *t = (const char *)p + sizeof hb;
    for (uint32_t k = 0; k < hb.n_jobs; k++) {
        job_telemetry_t jt; memcpy(&jt, t + k * sizeof jt, sizeof jt);
        job_t *j = job_find(jt.job_id);
        if (!j || j->state != JOB_RUNNING || j->worker_id != w->id) continue;
        j->cur_ram_mb = jt.ram_mb; j->page_faults = jt.page_faults;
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
    log_line("SCHEDULER", "Worker %u %s -> DRAINING (requested by worker)",
             w->id, worker_state_str(w->state));
    w->state = WORKER_DRAINING;
}

void sched_cancel(int idx, const msg_hdr_t *h, const void *p) {
    conn_t *c = &conns[idx];
    if (c->type != CONN_CLIENT || h->len != sizeof(id_req_t)) {
        conn_close(idx, "bad cancel"); return;
    }
    id_req_t q; memcpy(&q, p, sizeof q);
    simple_reply_t r; memset(&r, 0, sizeof r);
    job_t *j = job_find(q.id);

    if (!j) {
        snprintf(r.msg, sizeof r.msg, "No such job: %u", q.id);
    } else if (j->state == JOB_QUEUED || j->state == JOB_WAITING) {
        const char *old = job_state_str(j->state);
        job_set_state(j, JOB_CANCELLED, NULL);
        log_line("SCHEDULER", "Job %u cancelled by %s", j->id, c->username);
        job_event(j, "Job %u %s -> CANCELLED (requested by %s).", j->id, old, c->username);
        logs_job_finished(j);
        deps_on_job_final(j);
        r.ok = 1; snprintf(r.msg, sizeof r.msg, "Job %u cancelled", j->id);
    } else if (j->state == JOB_RUNNING) {
        worker_t *w = worker_find(j->worker_id);
        if (j->cancel_by[0]) {
            snprintf(r.msg, sizeof r.msg, "Job %u is already being cancelled", j->id);
        } 
        else if (!w || w->state == WORKER_DEAD)
        {
            snprintf(r.msg, sizeof r.msg, "Job %u's worker is unavailable", j->id);
        } 
        else 
        {
            safe_strcpy(j->cancel_by, sizeof j->cancel_by, c->username);
            kill_job_t k = { j->id, KILL_CANCEL };
            conn_queue(w->conn_idx, MSG_S_KILL_JOB, &k, sizeof k, NULL, 0);
            log_line("SCHEDULER", "Job %u RUNNING -> CANCELLED (kill sent, requested by %s)",
                     j->id, c->username);
            r.ok = 1; snprintf(r.msg, sizeof r.msg, "Cancel sent for Job %u", j->id);
        }
    } else 
    {
        snprintf(r.msg, sizeof r.msg, "Job %u already %s", j->id, job_state_str(j->state));
    }
    conn_queue(idx, MSG_SIMPLE_REPLY, &r, sizeof r, NULL, 0);
}