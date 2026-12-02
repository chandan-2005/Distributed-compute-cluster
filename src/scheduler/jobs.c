#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common/common.h"
#include "conn.h"
#include "jobs.h"

job_t    jobs[MAX_JOBS];
uint32_t next_job_id = 1;

job_t *job_find(uint32_t id) {
    if (id == 0 || id >= next_job_id) return NULL;
    return &jobs[id - 1];
}

int queue_len(void) {
    int n = 0;
    for (uint32_t i = 0; i + 1 < next_job_id; i++)
        if (jobs[i].state == JOB_QUEUED) n++;
    return n;
}

void job_set_state(job_t *j, job_state_t ns, const char *detail) {
    job_state_t old = j->state;
    j->state = ns;

    //a finished job will never restart, so its checkpoint is not needed
    if (ns == JOB_COMPLETED || ns == JOB_CANCELLED || ns == JOB_FAILED_PERMANENT) {
        free(j->ckpt);
        j->ckpt = NULL;
    }
    if (detail && *detail)
        log_line("[SCHEDULER]", "Job %u %s -> %s (%s)", j->id,
                 job_state_str(old), job_state_str(ns), detail);
    else
        log_line("[SCHEDULER]", "Job %u %s -> %s", j->id,
                 job_state_str(old), job_state_str(ns));
}

void job_event(const job_t *j, const char *fmt, ...) {
    /* only the submitting connection gets it, and only if that slot still
       holds the same user (slots get reused after a disconnect) */
    if (j->conn_idx < 0) return;
    conn_t *c = &conns[j->conn_idx];
    if (c->fd < 0 || c->type != CONN_CLIENT || strcmp(c->username, j->owner) != 0)
        return;
    event_t e;
    memset(&e, 0, sizeof e);
    e.job_id = j->id;
    int off = snprintf(e.text, sizeof e.text, "[Event] ");
    va_list ap; va_start(ap, fmt);
    vsnprintf(e.text + off, sizeof e.text - off, fmt, ap);
    va_end(ap);
    conn_queue(j->conn_idx, MSG_EVENT, &e, sizeof e, NULL, 0);
}