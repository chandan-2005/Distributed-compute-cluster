#include <stdio.h>
#include <string.h>
#include "common/common.h"
#include "conn.h"
#include "jobs.h"
#include "schedule.h"

//migrate <job_id>: tell the job's worker to stop it so it can move
void sched_migrate(int idx, const msg_hdr_t *h, const void *p)
{
    conn_t *c = &conns[idx];

    if (c->type != CONN_CLIENT || h->len != sizeof(id_req_t)) {
        conn_close(idx, "bad migrate");
        return;
    }

    id_req_t q;
    memcpy(&q, p, sizeof q);

    simple_reply_t r;
    memset(&r, 0, sizeof r);

    job_t *j = job_find(q.id);
    worker_t *w = NULL;

    for (int i = 0; j && i < nworkers; i++)
        if (workers[i].id == j->worker_id) w = &workers[i];

    if (!j) {
        snprintf(r.msg, sizeof r.msg, "No such job: %u", q.id);
    } else if (j->state != JOB_RUNNING) {
        snprintf(r.msg, sizeof r.msg, "Job %u is %s, only a RUNNING job can be migrated",
                 j->id, job_state_str(j->state));
    } else if (j->cancel_by[0]) {
        snprintf(r.msg, sizeof r.msg, "Job %u is being cancelled", j->id);
    } else if (j->migrating) {
        snprintf(r.msg, sizeof r.msg, "Job %u is already being migrated", j->id);
    } else if (!w || w->state == WORKER_DEAD) {
        snprintf(r.msg, sizeof r.msg, "Job %u's worker is unavailable", j->id);
    } else {
        //the job moves when the worker reports that it has stopped
        j->migrating = 1;
        kill_job_t k = { j->id, KILL_MIGRATE };
        conn_queue(w->conn_idx, MSG_S_MIGRATE_JOB, &k, sizeof k, NULL, 0);
        log_line("[SCHEDULER]", "Job %u migrate requested by %s (Worker %u)",
                 j->id, c->username, w->id);

        r.ok = 1;
        if (j->ckpt_number)
            snprintf(r.msg, sizeof r.msg,
                     "[Client] Migrating Job %u off Worker %u. It will resume from checkpoint #%u.",
                     j->id, w->id, j->ckpt_number);
        else
            snprintf(r.msg, sizeof r.msg,
                     "[Client] Migrating Job %u off Worker %u. It has no checkpoint, so it will start over.",
                     j->id, w->id);
    }

    conn_queue(idx, MSG_SIMPLE_REPLY, &r, sizeof r, NULL, 0);
}
