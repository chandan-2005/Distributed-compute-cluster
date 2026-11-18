#include <string.h>
#include "common.h"
#include "conn.h"

static uint32_t next_wid = 1001;

static void handle_login(int idx, const msg_hdr_t *h, const void *p) {
    conn_t *c = &conns[idx];
    login_req_t r;
    if (h->len != sizeof r) { conn_close(idx, "bad login size"); return; }
    memcpy(&r, p, sizeof r);
    r.username[MAX_USERNAME_LEN - 1] = '\0';
    if (!valid_username(r.username)) { conn_close(idx, "invalid username"); return; }
    c->type = CONN_CLIENT;
    safe_strcpy(c->username, sizeof c->username, r.username);
    conn_queue(idx, MSG_LOGIN_OK, NULL, 0, NULL, 0);
    log_line("SCHEDULER", "Client '%s' logged in", c->username);
}

static void handle_register(int idx, const msg_hdr_t *h, const void *p) {
    conn_t *c = &conns[idx];
    register_req_t r;
    if (h->len != sizeof r) { conn_close(idx, "bad register size"); return; }
    memcpy(&r, p, sizeof r);
    if (nworkers >= MAX_WORKERS) { conn_close(idx, "worker table full"); return; }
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
    log_line("SCHEDULER", "Worker %u connected. Cores: %u, RAM: %uMB, GPU: %u",
             w->id, r.cores, r.ram_mb, r.gpu);
}

void dispatch_msg(int idx, const msg_hdr_t *h, const void *p) {
    conn_t *c = &conns[idx];
    switch (h->type) {
    case MSG_LOGIN:      handle_login(idx, h, p); break;
    case MSG_W_REGISTER: handle_register(idx, h, p); break;
    default:
        if (c->type == CONN_UNKNOWN) { conn_close(idx, "message before login"); return; }
        log_line("SCHEDULER", "Unhandled message type %u", h->type);
    }
}

void on_conn_closed(int idx) {
    conns[idx].type == CONN_WORKER
        ? log_line("SCHEDULER", "Worker %u disconnected", conns[idx].worker_id)
        : (void)0;
    /* TODO: mark worker DEAD and rescue its jobs (Milestone 2) */
}