#include <stdio.h>
#include <string.h>
#include "common/common.h"
#include "conn.h"
#include "jobs.h"
#include "cron.h"


#define MAX_CRONS 256


typedef struct 
{
    uint32_t id, every_sec, runs;
    int      active;
    long long next_ms;
    int      conn_idx;
    char     owner[MAX_USERNAME_LEN];
    char     path[MAX_PATH_LEN];
    uint32_t cores, ram_mb, gpu, time_sec, prio, preemptible, group_id;
} cron_t;


static cron_t crons[MAX_CRONS];
static uint32_t ncrons = 0;          /* ids are index + 1, never reused */


uint32_t cron_register(int conn_idx, const char *owner, const submit_req_t *r)
{
    if (ncrons >= MAX_CRONS) return 0;
    cron_t *t = &crons[ncrons];
    memset(t, 0, sizeof *t);
    t->id = ++ncrons;
    t->active = 1;
    t->every_sec = r->every_sec;
    t->conn_idx = conn_idx;
    t->next_ms = now_ms();                       /* first copy goes in immediately */
    safe_strcpy(t->owner, sizeof t->owner, owner);
    safe_strcpy(t->path, sizeof t->path, r->path);
    t->cores = r->cores; 
    t->ram_mb = r->ram_mb; 
    t->gpu = r->gpu;
    t->time_sec = r->time_sec; 
    t->prio = r->prio;
    t->preemptible = r->preemptible; 
    t->group_id = r->group_id;
    log_line("[SCHEDULER]", "Cron %u registered by %s: %s every %us",
             t->id, t->owner, t->path, t->every_sec);
    return t->id;
}

static void inject(cron_t *t, long long now)
{
    if (next_job_id > MAX_JOBS 
        || queue_len() >= QUEUE_CAPACITY) 
    {
        log_line("[SCHEDULER]", "Cron %u run skipped (queue full)", t->id);
        return;                                  /* retried at the next interval */
    }
    job_t *j = &jobs[next_job_id - 1];
    memset(j, 0, sizeof *j);
    j->id = next_job_id++;
    j->conn_idx = t->conn_idx;

    safe_strcpy(j->owner, sizeof j->owner, t->owner);
    safe_strcpy(j->path, sizeof j->path, t->path);
    j->cores = t->cores; 
    j->ram_mb = t->ram_mb; 
    j->gpu = t->gpu;
    j->time_sec = t->time_sec; 
    j->prio = t->prio;
    j->preemptible = t->preemptible; 
    j->group_id = t->group_id;

    j->state = JOB_QUEUED;
    j->submit_ms = now;
    j->queued_ms = now;
    t->runs++;
    log_line("[SCHEDULER]", "Cron %u injected Job %u (run #%u) for %s",
             t->id, j->id, t->runs, t->owner);
    job_event(j, "Cron %u injected Job %u (run #%u).", t->id, j->id, t->runs);
}

void cron_tick(void)
{
    long long now = now_ms();
    for (uint32_t i = 0; i < ncrons; i++) 
    {
        cron_t *t = &crons[i];
        if (!t->active || now < t->next_ms) continue;
        inject(t, now);
        t->next_ms += (long long)t->every_sec * 1000;
        if (t->next_ms <= now) t->next_ms = now + (long long)t->every_sec * 1000;
    }
}

void cron_list(int idx)
{
    cron_info_t list[MAX_CRONS];
    uint32_t n = 0;

    for (uint32_t i = 0; i < ncrons; i++) 
    {
        cron_t *t = &crons[i];
        if (!t->active) continue;
        memset(&list[n], 0, sizeof list[n]);
        list[n].cron_id = t->id;
        list[n].every_sec = t->every_sec;
        list[n].runs = t->runs;
        safe_strcpy(list[n].owner, sizeof list[n].owner, t->owner);
        safe_strcpy(list[n].path, sizeof list[n].path, t->path);
        n++;
    }

    crons_reply_t hdr = { n };
    conn_queue(idx, MSG_CRONS_REPLY, &hdr, sizeof hdr, list, n * sizeof list[0]);
}

void cron_cancel(int idx, const msg_hdr_t *h, const void *p)
{
    conn_t *c = &conns[idx];
    if (c->type != CONN_CLIENT 
        || h->len != sizeof(id_req_t)) 
    {
        conn_close(idx, "bad cancel-cron");
        return;
    }
    id_req_t q;
    memcpy(&q, p, sizeof q);
    simple_reply_t r;
    memset(&r, 0, sizeof r);
    if (q.id == 0 || q.id > ncrons) 
    {
        snprintf(r.msg, sizeof r.msg, "No such cron template: %u", q.id);
    } 
    else if (!crons[q.id - 1].active) 
    {
        snprintf(r.msg, sizeof r.msg, "Cron template %u is already cancelled", q.id);
    } 
    else 
    {
        crons[q.id - 1].active = 0;
        log_line("[SCHEDULER]", "Cron %u cancelled by %s", q.id, c->username);
        r.ok = 1;
        snprintf(r.msg, sizeof r.msg, "Cron template %u cancelled", q.id);
    }

    conn_queue(idx, MSG_SIMPLE_REPLY, &r, sizeof r, NULL, 0);
}

void cron_conn_closed(int idx)
{
    for (uint32_t i = 0; i < ncrons; i++)
        if (crons[i].conn_idx == idx) crons[i].conn_idx = -1;
}