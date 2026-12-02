
#include <string.h>
#include "common/common.h"
#include "conn.h"
#include "jobs.h"
#include "preempt.h"
#include "stdlib.h"

#define MAX_CAND 256

/* lowest priority first (highest number); among equals, newest first */

static int cmp_victim(const void *a, const void *b)
{
    const job_t *x = *(job_t *const *)a, *y = *(job_t *const *)b;
    if (x->prio != y->prio) return x->prio > y->prio ? -1 : 1;
    return (x->id < y->id) - (x->id > y->id);
}

int preempt_hold_active(job_t *j) {
    if (!j->hold_for) return 0;
    job_t *p = job_find(j->hold_for);

    if (p && (p->state == JOB_QUEUED || p->state == JOB_WAITING)) return 1;
    j->hold_for = 0;       /* P1 started, or was cancelled or failed: release */
    return 0;
}

worker_t *preempt_for(job_t *j)
{
    worker_t *best_w = NULL;
    job_t *best_v[MAX_CAND]; int best_n = 0;

    for (int wi = 0; wi < nworkers; wi++) 
    {
        worker_t *w = &workers[wi];
        if (w->state != WORKER_ALIVE) continue;
        job_t *cand[MAX_CAND]; int n = 0;
        for (uint32_t i = 0; i + 1 < next_job_id && n < MAX_CAND; i++) 
        {
            job_t *v = &jobs[i];
            if (v->state == JOB_RUNNING && v->worker_id == w->id &&
                v->preemptible && !v->cancel_by[0] && v->prio > j->prio)
                cand[n++] = v;
        }
        qsort(cand, n, sizeof cand[0], cmp_victim);

        uint32_t fc = w->cores_free, fr = w->ram_free, fg = w->gpu_free;
        int take = 0;
        while (take < n && !(fc >= j->cores && fr >= j->ram_mb && fg >= j->gpu)) 
        {
            fc += cand[take]->cores; 
            fr += cand[take]->ram_mb; 
            fg += cand[take]->gpu;
            take++;                                   /* just enough, no more */
        }
        if (!(fc >= j->cores && fr >= j->ram_mb && fg >= j->gpu)) continue;
        if (!best_w || take < best_n) 
        {               /* fewest victims wins */
            best_w = w; best_n = take;
            memcpy(best_v, cand, take * sizeof cand[0]);
        }
    }

    if (!best_w) return NULL;

    long long now = now_ms();

    for (int i = 0; i < best_n; i++) {
        job_t *v = best_v[i];
        kill_job_t k = { v->id, KILL_PREEMPT };

        conn_queue(best_w->conn_idx, MSG_S_KILL_JOB, &k, sizeof k, NULL, 0);
        best_w->cores_free += v->cores; 
        best_w->ram_free += v->ram_mb;
        best_w->gpu_free += v->gpu;

        if (best_w->running_jobs) best_w->running_jobs--;
        log_line("[SCHEDULER]", "Job %u preempted on Worker %u by Job %u",
                 v->id, best_w->id, j->id);
        v->worker_id = 0;

        if (v->attempt) v->attempt--;                 /* preemption is not a fault */
        v->hold_for = j->id;
        v->queued_ms = now;
        job_set_state(v, JOB_QUEUED, "preempted");
        job_event(v, "Job %u preempted by Job %u, moved back to QUEUED.", v->id, j->id);
    }

    return best_w;
}