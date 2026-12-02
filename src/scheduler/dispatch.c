#include <string.h>
#include <stdio.h>
#include "common/common.h"
#include "conn.h"
#include "jobs.h"
#include "schedule.h"
#include "logs.h"
#include "deps.h"
#include "cron.h"


static uint32_t next_wid = 1001;
static void handle_submit(int idx, const msg_hdr_t *h, const void *p);
static void handle_nodes(int idx);
static void handle_status(int idx, const msg_hdr_t *h, const void *p);

static void handle_login(int idx, const msg_hdr_t *h, const void *p) {
    conn_t *c = &conns[idx];
    login_req_t r;
    if (h->len != sizeof r) 
    { 
        conn_close(idx, "bad login size"); 
        return; 
    }
    memcpy(&r, p, sizeof r);
    r.username[MAX_USERNAME_LEN - 1] = '\0';
    if (!valid_username(r.username)) 
    { 
        conn_close(idx, "invalid username"); 
        return; 
    }
    c->type = CONN_CLIENT;
    safe_strcpy(c->username, sizeof c->username, r.username);
    conn_queue(idx, MSG_LOGIN_OK, NULL, 0, NULL, 0);
    log_line("[SCHEDULER]", "Client '%s' logged in", c->username);
}

static void handle_register(int idx, const msg_hdr_t *h, const void *p) {
    conn_t *c = &conns[idx];
    register_req_t r;
    if (h->len != sizeof r) 
    { 
        conn_close(idx, "bad register size"); 
        return; 
    }
    memcpy(&r, p, sizeof r);
    if (nworkers >= MAX_WORKERS) 
    { 
        conn_close(idx, "worker table full"); 
        return; 
    }
    worker_t *w = &workers[nworkers++];
    memset(w, 0, sizeof *w);
    w->id = next_wid++;
    w->conn_idx = idx;
    w->state = WORKER_ALIVE;
    w->cores_total = w->cores_free = r.cores;
    w->ram_total = w->ram_free = r.ram_mb;
    w->gpu_total = w->gpu_free = r.gpu;
    w->last_hb_ms = now_ms();
    c->type = CONN_WORKER;
    c->worker_id = w->id;
    register_ok_t ok = { w->id };
    conn_queue(idx, MSG_S_REGISTER_OK, &ok, sizeof ok, NULL, 0);
    log_line("[SCHEDULER]", "Worker %u connected. Cores: %u, RAM: %uMB, GPU: %u",
             w->id, r.cores, r.ram_mb, r.gpu);
    schedule_pass();   /* try to assign jobs to this new worker */
}

void dispatch_msg(int idx, const msg_hdr_t *h, const void *p) {
    conn_t *c = &conns[idx];
    switch (h->type) {
    case MSG_LOGIN:      handle_login(idx, h, p); break;
    case MSG_W_REGISTER: handle_register(idx, h, p); break;
    case MSG_SUBMIT: handle_submit(idx, h, p); break;
    case MSG_W_JOB_DONE:  sched_job_done(idx, h, p); break;
    case MSG_W_HEARTBEAT: sched_heartbeat(idx, h, p); break;
    case MSG_CANCEL:  sched_cancel(idx, h, p); break;
    case MSG_W_DRAIN: sched_drain(idx); break;
    case MSG_W_OUTPUT: logs_on_output(idx, h, p); break;
    case MSG_LOGS:     logs_on_request(idx, h, p); break;
    case MSG_CRONS:
        if (c->type != CONN_CLIENT) { conn_close(idx, "command before login"); return; }
        cron_list(idx);
        break;
    case MSG_CANCEL_CRON: cron_cancel(idx, h, p); break;
    case MSG_NODES:
    case MSG_STATUS:
        if (c->type != CONN_CLIENT) { conn_close(idx, "command before login"); return; }
        if (h->type == MSG_NODES) handle_nodes(idx);
        else handle_status(idx, h, p);
        break;
    case MSG_W_NEED_BINARY:  sched_need_binary(idx, h, p); break;
    case MSG_W_CACHE_REPORT: sched_cache_report(idx, h, p); break;
    case MSG_W_CHECKPOINT:   sched_checkpoint(idx, h, p); break;
    case MSG_MIGRATE:        sched_migrate(idx, h, p); break;
    default:
        if (c->type == CONN_UNKNOWN) { conn_close(idx, "message before login"); return; }
        log_line("[SCHEDULER]", "Unhandled message type %u", h->type);
    }
}

void on_conn_closed(int idx) {
    conn_t *c = &conns[idx];
    if (c->type == CONN_WORKER)
        sched_worker_lost(c->worker_id);

    for (uint32_t i = 0; i + 1 < next_job_id; i++)
        if (jobs[i].conn_idx == idx) jobs[i].conn_idx = -1;
    cron_conn_closed(idx);
}

static void handle_submit(int idx, const msg_hdr_t *h, const void *p) {
    conn_t *c = &conns[idx];
    if (c->type != CONN_CLIENT) 
    { 
        conn_close(idx, "submit before login"); 
        return; 
    }
    if (h->len != sizeof(submit_req_t)) 
    { 
        conn_close(idx, "bad submit size"); 
        return; 
    }
    submit_req_t r;
    memcpy(&r, p, sizeof r);
    r.path[MAX_PATH_LEN - 1] = '\0';

    submit_reply_t rep;
    memset(&rep, 0, sizeof rep);

    const char *err = NULL;
    if (r.path[0] == '\0')                       err = "missing binary";
    else if (r.cores == 0)                       err = "-cores must be at least 1";
    else if (r.ram_mb == 0)                      err = "-ram must be at least 1";
    else if (r.time_sec == 0)                    err = "-time must be at least 1";
    else if (r.prio < 1 || r.prio > 3)           err = "-prio must be 1, 2 or 3";
    else if (next_job_id > MAX_JOBS)             err = "job table full";

    if (err) {
        rep.ok = SUBMIT_INVALID;
        safe_strcpy(rep.msg, sizeof rep.msg, err);
        conn_queue(idx, MSG_SUBMIT_REPLY, &rep, sizeof rep, NULL, 0);
        return;
    }

    if (r.every_sec != 0) 
    {
        if (r.ndeps != 0 || r.ndep_groups != 0) 
        {
            rep.ok = SUBMIT_INVALID;
            safe_strcpy(rep.msg, sizeof rep.msg, "-every cannot be combined with -depends-on");
        } 
        else 
        {
            uint32_t tid = cron_register(idx, c->username, &r);
            if (tid == 0) 
            {
                rep.ok = SUBMIT_INVALID;
                safe_strcpy(rep.msg, sizeof rep.msg, "cron template table full");
            } 
            else 
            {
                rep.ok = SUBMIT_OK;
                rep.job_id = tid;                       /* template id, not a job id */
                snprintf(rep.msg, sizeof rep.msg, "Cron template %u registered", tid);
            }
        }

        conn_queue(idx, MSG_SUBMIT_REPLY, &rep, sizeof rep, NULL, 0);
        return;
    }


    uint32_t dids[MAX_DEPS], nd = 0;
    char derr[MAX_REASON_LEN];
    if (deps_resolve(&r, dids, &nd, derr, sizeof derr) < 0)
     {
        rep.ok = SUBMIT_BAD_DEP;
        safe_strcpy(rep.msg, sizeof rep.msg, derr);
        conn_queue(idx, MSG_SUBMIT_REPLY, &rep, sizeof rep, NULL, 0);
        return;
    }

    if (queue_len() >= QUEUE_CAPACITY && nd==0) 
    {
        rep.ok = SUBMIT_QUEUE_FULL;
        safe_strcpy(rep.msg, sizeof rep.msg, "QUEUE_FULL");
        conn_queue(idx, MSG_SUBMIT_REPLY, &rep, sizeof rep, NULL, 0);
        log_line("[SCHEDULER]", "Submit from %s rejected: QUEUE_FULL", c->username);
        return;
    }

    job_t *j = &jobs[next_job_id - 1];
    memset(j, 0, sizeof *j);
    j->id = next_job_id++;
    j->conn_idx = idx;
    safe_strcpy(j->owner, sizeof j->owner, c->username);
    safe_strcpy(j->path, sizeof j->path, r.path);
    j->cores = r.cores; 
    j->ram_mb = r.ram_mb; 
    j->gpu = r.gpu;
    j->time_sec = r.time_sec; j->prio = r.prio;
    j->preemptible = r.preemptible;
     j->group_id = r.group_id;
    j->ndeps = nd;
    memcpy(j->dep_ids, dids, nd * sizeof dids[0]);
    j->state = nd ? JOB_WAITING : JOB_QUEUED;
    j->submit_ms = now_ms();
    j->queued_ms = j->submit_ms;

    rep.ok = SUBMIT_OK;
    rep.job_id = j->id;
    if (nd) 
    {
        int off = snprintf(rep.msg, sizeof rep.msg, "WAITING on Job");
        for (uint32_t i = 0; i < nd && off < (int)sizeof rep.msg; i++)
            off += snprintf(rep.msg + off, sizeof rep.msg - off, "%s%u", i ? "," : " ", dids[i]);
    }
    conn_queue(idx, MSG_SUBMIT_REPLY, &rep, sizeof rep, NULL, 0);
    log_line("[SCHEDULER]", "Job %u SUBMITTED by %s", j->id, j->owner);
    if (nd) deps_on_job_final(NULL);   /* deps may already be COMPLETED or failed */
    schedule_pass();   /* try to assign this new job to a worker */
}


static void handle_nodes(int idx) {
    node_info_t list[MAX_WORKERS];
    uint32_t n = 0;
    for (int i = 0; i < nworkers; i++) {
        worker_t *w = &workers[i];
        list[n++] = (node_info_t){
            w->id, w->state,
            w->cores_free, w->cores_total,
            w->ram_free, w->ram_total,
            w->gpu_free, w->gpu_total,
            w->running_jobs };
    }
    nodes_reply_t hdr = { n };
    conn_queue(idx, MSG_NODES_REPLY, &hdr, sizeof hdr, list, n * sizeof list[0]);
}


static void handle_status(int idx, const msg_hdr_t *h, const void *p) {
    if (h->len != sizeof(id_req_t)) { conn_close(idx, "bad status size"); return; }
    id_req_t q; memcpy(&q, p, sizeof q);

    status_reply_t s;
    memset(&s, 0, sizeof s);
    job_t *j = job_find(q.id);
    if (j) {
        s.found = 1;
        s.job_id = j->id; s.state = j->state; 
        s.attempt = j->attempt;
        s.worker_id = j->worker_id;
        safe_strcpy(s.owner, sizeof s.owner, j->owner);
        s.cores = j->cores; 
        s.ram_mb = j->ram_mb; 
        s.gpu = j->gpu;
        s.prio = j->prio;
        s.cur_ram_mb = j->cur_ram_mb; 
        s.peak_ram_mb = j->peak_ram_mb;
        s.page_faults = j->page_faults; 
        s.cpu_time_ms = j->cpu_time_ms;
        s.has_checkpoint = j->ckpt_number > 0;
        s.ckpt_number = j->ckpt_number;
        s.ckpt_size = j->ckpt_size;
        if (s.has_checkpoint)
            s.ckpt_age_sec = (uint32_t)((now_ms() - j->ckpt_ms) / 1000);
        safe_strcpy(s.reason, sizeof s.reason, j->reason);
        s.ndeps = j->ndeps;
        memcpy(s.dep_ids, j->dep_ids, sizeof s.dep_ids);
    }
    conn_queue(idx, MSG_STATUS_REPLY, &s, sizeof s, NULL, 0);
}