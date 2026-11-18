#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include "common.h"
#include "net.h"
#include "conn.h"

conn_t   conns[MAX_CONNS];
worker_t workers[MAX_WORKERS];
int      nworkers = 0;
static uint32_t next_worker_id = 1001;

/* implemented in dispatch.c */
void dispatch_msg(int idx, const msg_hdr_t *hdr, const void *payload);
void on_conn_closed(int idx);

void conn_init(void) {
    for (int i = 0; i < MAX_CONNS; i++) conns[i].fd = -1;
}

int conn_accept(int listen_fd) {
    int fd = accept(listen_fd, NULL, NULL);
    if (fd < 0) return -1;
    int slot = -1;
    for (int i = 0; i < MAX_CONNS; i++) if (conns[i].fd < 0) { slot = i; break; }
    if (slot < 0) { close(fd); log_line("SCHEDULER", "Connection table full"); return -1; }
    set_nonblocking(fd);
    memset(&conns[slot], 0, sizeof conns[slot]);
    conns[slot].fd = fd;
    conns[slot].type = CONN_UNKNOWN;
    return slot;
}

void conn_close(int idx, const char *why) {
    conn_t *c = &conns[idx];
    if (c->fd < 0) return;
    log_line("SCHEDULER", "Connection %d closed (%s)", idx, why);
    on_conn_closed(idx);              /* worker death / client cleanup */
    close(c->fd);
    free(c->inbuf);
    free(c->outbuf);
    memset(c, 0, sizeof *c);
    c->fd = -1;
}

int conn_queue(int idx, uint32_t type, const void *a, uint32_t alen,
               const void *b, uint32_t blen) {
    conn_t *c = &conns[idx];
    if (c->fd < 0) return -1;
    size_t need = sizeof(msg_hdr_t) + alen + blen;
    /* compact already-sent bytes */
    if (c->out_sent > 0 && c->out_sent == c->out_len) c->out_len = c->out_sent = 0;
    if (c->out_len + need > c->out_cap) {
        size_t cap = c->out_cap ? c->out_cap : 4096;
        while (cap < c->out_len + need) cap *= 2;
        char *nb = realloc(c->outbuf, cap);
        if (!nb) return -1;
        c->outbuf = nb; c->out_cap = cap;
    }
    msg_hdr_t h = { type, alen + blen };
    memcpy(c->outbuf + c->out_len, &h, sizeof h);          c->out_len += sizeof h;
    if (alen) { memcpy(c->outbuf + c->out_len, a, alen);   c->out_len += alen; }
    if (blen) { memcpy(c->outbuf + c->out_len, b, blen);   c->out_len += blen; }
    return 0;
}

void conn_on_writable(int idx) {
    conn_t *c = &conns[idx];
    while (c->out_sent < c->out_len) {
        ssize_t w = send(c->fd, c->outbuf + c->out_sent, c->out_len - c->out_sent, 0);
        if (w < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            if (errno == EINTR) continue;
            conn_close(idx, "write error");
            return;
        }
        c->out_sent += (size_t)w;
    }
    c->out_len = c->out_sent = 0;
}

void conn_on_readable(int idx) {
    conn_t *c = &conns[idx];
    char tmp[16384];
    ssize_t n = recv(c->fd, tmp, sizeof tmp, 0);
    if (n == 0) { conn_close(idx, "peer closed"); return; }
    if (n < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
            conn_close(idx, "read error");
        return;
    }
    if (c->in_len + (size_t)n > c->in_cap) {
        size_t cap = c->in_cap ? c->in_cap : 4096;
        while (cap < c->in_len + (size_t)n) cap *= 2;
        char *nb = realloc(c->inbuf, cap);
        if (!nb) { conn_close(idx, "out of memory"); return; }
        c->inbuf = nb; c->in_cap = cap;
    }
    memcpy(c->inbuf + c->in_len, tmp, (size_t)n);
    c->in_len += (size_t)n;

    size_t off = 0;
    while (off < c->in_len) {
        msg_hdr_t hdr; const void *payload = NULL;
        int used = parse_msg(c->inbuf + off, c->in_len - off, &hdr, &payload);
        if (used < 0) { conn_close(idx, "corrupt message"); return; }
        if (used == 0) break;                       /* incomplete, wait for more */
        dispatch_msg(idx, &hdr, payload);
        if (conns[idx].fd < 0) return;              /* closed during dispatch */
        off += (size_t)used;
    }
    if (off > 0) {
        memmove(c->inbuf, c->inbuf + off, c->in_len - off);
        c->in_len -= off;
    }
}