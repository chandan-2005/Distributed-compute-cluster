#include <stdlib.h>
#include <string.h>
#include "common/common.h"
#include "conn.h"
#include "jobs.h"
#include "schedule.h"

//a worker sends this whenever a running job saves its progress
void sched_checkpoint(int idx, const msg_hdr_t *h, const void *p)
{
    conn_t *c = &conns[idx];
    ckpt_hdr_t hdr;

    if (c->type != CONN_WORKER || h->len < sizeof(hdr)) {
        conn_close(idx, "bad checkpoint message");
        return;
    }

    memcpy(&hdr, p, sizeof(hdr));

    if ((uint64_t)h->len != (uint64_t)sizeof(hdr) + hdr.size) {
        conn_close(idx, "bad checkpoint size");
        return;
    }

    job_t *j = job_find(hdr.job_id);

    if (!j || j->state != JOB_RUNNING || j->worker_id != c->worker_id) {
        log_line("[SCHEDULER]", "Ignoring stale checkpoint for Job %u",
                 hdr.job_id);
        return;
    }

    unsigned char *copy = NULL;

    if (hdr.size > 0) {
        copy = malloc(hdr.size);

        if (!copy)
            return;

        memcpy(copy, (const char *)p + sizeof(hdr), hdr.size);
    }

    //only the latest checkpoint is kept
    free(j->ckpt);
    j->ckpt = copy;
    j->ckpt_size = hdr.size;
    j->ckpt_number = hdr.number;
    j->ckpt_ms = now_ms();

    log_line("[SCHEDULER]", "Job %u checkpoint #%u stored (%u bytes)",
             j->id, hdr.number, hdr.size);
}
