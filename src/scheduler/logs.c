#include <stdlib.h>
#include <string.h>
#include "stdio.h"
#include "common/common.h"
#include "conn.h"
#include "jobs.h"
#include "logs.h"

static void append(job_t *j, const char *d, size_t n) {
    if (n >= LOG_BUFFER_BYTES) {              /* keep only the newest 64 KB */
        d += n - LOG_BUFFER_BYTES; n = LOG_BUFFER_BYTES; j->out_len = 0;
    }
    if (!j->out && !(j->out = malloc(LOG_BUFFER_BYTES))) return;
    if (j->out_len + n > LOG_BUFFER_BYTES) {
        size_t drop = j->out_len + n - LOG_BUFFER_BYTES;
        memmove(j->out, j->out + drop, j->out_len - drop);
        j->out_len -= (uint32_t)drop;
    }
    memcpy(j->out + j->out_len, d, n);
    j->out_len += (uint32_t)n;
}

static void send_data(int idx, uint32_t job_id, const char *d, size_t n) {
    output_chunk_t oc = { job_id, (uint32_t)n };
    conn_queue(idx, MSG_LOG_DATA, &oc, sizeof oc, d, (uint32_t)n);
}

static int is_final(job_state_t s) {
    return s == JOB_COMPLETED || s == JOB_FAILED ||
           s == JOB_CANCELLED || s == JOB_FAILED_PERMANENT;
}

void logs_on_output(int idx, const msg_hdr_t *h, const void *p) {
    if (conns[idx].type != CONN_WORKER || h->len < sizeof(output_chunk_t)) return;
    output_chunk_t oc; memcpy(&oc, p, sizeof oc);
    if (h->len != sizeof oc + oc.len) { conn_close(idx, "bad output size"); return; }
    job_t *j = job_find(oc.job_id);
    if (!j || j->worker_id != conns[idx].worker_id) return;     /* stale or foreign */
    const char *text = (const char *)p + sizeof oc;
    append(j, text, oc.len);
    for (int i = 0; i < MAX_CONNS; i++)                         /* forward live */
        if (conns[i].fd >= 0 && conns[i].type == CONN_CLIENT &&
            conns[i].following_job == j->id)
            send_data(i, j->id, text, oc.len);
}

void logs_on_request(int idx, const msg_hdr_t *h, const void *p) {
    conn_t *c = &conns[idx];
    if (c->type != CONN_CLIENT) { conn_close(idx, "logs before login"); return; }
    if (h->len != sizeof(logs_req_t)) { conn_close(idx, "bad logs size"); return; }
    logs_req_t q; memcpy(&q, p, sizeof q);
    if (q.job_id == 0) { c->following_job = 0; return; }        /* client hit Ctrl+C */

    job_t *j = job_find(q.job_id);
    if (!j) {
        simple_reply_t e = { 0, "" };
        snprintf(e.msg, sizeof e.msg, "No such job: %u", q.job_id);
        conn_queue(idx, MSG_ERROR, &e, sizeof e, NULL, 0);
        return;
    }
    if (j->out_len) send_data(idx, j->id, j->out, j->out_len);
    if (is_final(j->state) || !q.follow) {
        id_req_t end = { j->id };
        conn_queue(idx, MSG_LOG_END, &end, sizeof end, NULL, 0);
        return;
    }
    c->following_job = j->id;
    log_line("[SCHEDULER]", "Client '%s' following Job %u logs", c->username, j->id);
}

void logs_job_finished(job_t *j) {
    id_req_t end = { j->id };
    for (int i = 0; i < MAX_CONNS; i++)
        if (conns[i].fd >= 0 && conns[i].following_job == j->id) {
            conn_queue(i, MSG_LOG_END, &end, sizeof end, NULL, 0);
            conns[i].following_job = 0;
        }
}