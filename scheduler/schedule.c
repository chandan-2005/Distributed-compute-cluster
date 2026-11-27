#include <stdlib.h>
#include <string.h>
#include "common.h"
#include "net.h"
#include "conn.h"
#include "jobs.h"
#include "schedule.h"
#include "logs.h"
int sched_use_priority = 0;

static job_t   *order[MAX_JOBS];
static long long pass_now;

static worker_t *worker_find(uint32_t id) {
    for (int i = 0; i < nworkers; i++)
        if (workers[i].id == id) return &workers[i];
    return NULL;
}

static uint32_t eff_prio(const job_t *j) {
    long long waited = (pass_now - j->queued_ms) / 10000;   /* every 10 s = 1 level */
    long long p = (long long)j->prio - waited;
    return p < 1 ? 1 : (uint32_t)p;
}

static int cmp_fifo(const void *a, const void *b) {
    const job_t *x = *(job_t *const *)a, *y = *(job_t *const *)b;
    return (x->id > y->id) - (x->id < y->id);
}

static int cmp_prio(const void *a, const void *b) {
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

static void send_assignment(job_t *j, worker_t *w) {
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

static void start_job(job_t *j, worker_t *w) {
    w->cores_free -= j->cores; w->ram_free -= j->ram_mb; w->gpu_free -= j->gpu;
    w->running_jobs++;
    j->worker_id = w->id;
    j->attempt++;
    job_set_state(j, JOB_RUNNING, NULL);
    send_assignment(j, w);
    job_event(j, "Job %u RUNNING on Worker %u.", j->id, w->id);
}

void schedule_pass(void) {
    pass_now = now_ms();
    size_t n = 0;
    for (uint32_t i = 0; i + 1 < next_job_id; i++)          /* 1. QUEUED jobs only */
        if (jobs[i].state == JOB_QUEUED) order[n++] = &jobs[i];
    if (n == 0) return;
    qsort(order, n, sizeof order[0], sched_use_priority ? cmp_prio : cmp_fifo);

    for (size_t k = 0; k < n; k++) {
        job_t *j = order[k];
        worker_t *best = NULL, *second = NULL;
        int nq = 0;
        for (int i = 0; i < nworkers; i++) {                /* 2. match */
            worker_t *w = &workers[i];
            if (!qualifies(w, j)) continue;
            nq++;
            if (!best || better(w, best)) { second = best; best = w; }
            else if (!second || better(w, second)) second = w;
        }
        if (!best) {                                        /* 4. no match */
            if (sched_use_priority) continue;
            break;                                          /* FIFO: oldest blocks the rest */
        }
        if (nq > 1)                                         /* 3. choose, and log why */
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

    if (d.final_state == JOB_COMPLETED) {
        job_set_state(j, JOB_COMPLETED, NULL);
        job_event(j, "Job %u COMPLETED successfully.", j->id);
    } else {
        job_state_t s = d.final_state == JOB_CANCELLED ? JOB_CANCELLED : JOB_FAILED;
        job_set_state(j, s, d.diagnosis);
        job_event(j, "Job %u %s. Reason: %s", j->id, job_state_str(s), d.diagnosis);
    }
    logs_job_finished(j);
    schedule_pass();
}

void sched_heartbeat(int idx, const msg_hdr_t *h, const void *p) {
    conn_t *c = &conns[idx];
    if (c->type != CONN_WORKER || h->len < sizeof(heartbeat_t)) return;
    worker_t *w = worker_find(c->worker_id);
    if (!w) return;
    heartbeat_t hb; memcpy(&hb, p, sizeof hb);
    w->cpu_load = hb.cpu_load_pct > 100 ? 100 : hb.cpu_load_pct;
    w->last_hb_ms = now_ms();
    w->missed = 0;
    /* TODO M2: SUSPECTED -> ALIVE, per-job telemetry, timeouts */
}