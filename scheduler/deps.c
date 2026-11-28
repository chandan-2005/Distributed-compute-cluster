/* deps.c */
#include <stdio.h>
#include <string.h>
#include "common.h"
#include "jobs.h"
#include "logs.h"
#include "deps.h"


static int is_bad(job_state_t s) {
    return s == JOB_FAILED || 
    s == JOB_FAILED_PERMANENT || 
    s == JOB_CANCELLED;
}

static int add_id(uint32_t *ids, uint32_t *n, uint32_t id) {
    for (uint32_t i = 0; i < *n; i++) if (ids[i] == id) return 0;   /* dedupe */
    if (*n >= MAX_DEPS) return -1;
    ids[(*n)++] = id;
    return 0;
}

int deps_resolve(
    const submit_req_t *r, 
    uint32_t *ids, uint32_t *n,
    char *err, size_t errlen) {

    *n = 0;
    if (r->ndeps > MAX_DEPS || r->ndep_groups > MAX_DEPS) 
    {
        snprintf(err, errlen, "too many dependencies"); return -1;
    }
    for (uint32_t i = 0; i < r->ndeps; i++) 
    {
        if (!job_find(r->dep_ids[i])) {
            snprintf(err, errlen, "dependency Job %u does not exist", r->dep_ids[i]);
            return -1;
        }
        if (add_id(ids, n, r->dep_ids[i]) < 0) goto full;
    }
    for (uint32_t g = 0; g < r->ndep_groups; g++) 
    {
        int found = 0;
        for (uint32_t i = 0; i + 1 < next_job_id; i++)
            if (jobs[i].group_id == r->dep_groups[g]) {
                found = 1;
                if (add_id(ids, n, jobs[i].id) < 0) goto full;
            }
        if (!found) 
        {
            snprintf(err, errlen, "group %u does not exist", r->dep_groups[g]);
            return -1;
        }
    }
    return 0;
full:
    snprintf(err, errlen, "too many dependencies (max %d)", MAX_DEPS);
    return -1;
}

/* Re-evaluate every WAITING job. Loops until nothing changes so cancels cascade. */
void deps_on_job_final(job_t *trigger) 
{
    (void)trigger;
    int changed = 1;
    while (changed) 
    {
        changed = 0;
        for (uint32_t i = 0; i + 1 < next_job_id; i++) 
        {
            job_t *j = &jobs[i];
            if (j->state != JOB_WAITING) continue;
            int bad = 0, pending = 0;
            uint32_t bad_id = 0;
            for (uint32_t d = 0; d < j->ndeps; d++) 
            {
                job_t *dep = job_find(j->dep_ids[d]);
                if (dep && is_bad(dep->state)) { bad = 1; bad_id = dep->id; break; }
                if (!dep || dep->state != JOB_COMPLETED) pending = 1;
            }
            if (bad) 
            {
                snprintf(j->reason, sizeof j->reason, "dependency Job %u did not complete", bad_id);
                job_set_state(j, JOB_CANCELLED, j->reason);

                job_event(j, "Job %u CANCELLED (dependency Job %u failed or was cancelled).",
                          j->id, bad_id);
                logs_job_finished(j);
                changed = 1;
            } else if (!pending) 
            {
                job_set_state(j, JOB_QUEUED, "dependencies satisfied");
                j->queued_ms = now_ms();

                job_event(j, "Job %u moved from WAITING to QUEUED (dependency satisfied).", j->id);
                changed = 1;
            }
        }
    }
}