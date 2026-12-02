#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>

#include "session.h"

#define INITIAL_CAP 4096
#define READ_CHUNK 16384

void session_init(Session *s, int fd) {
    s->fd = fd;
    s->inbuf = NULL;
    s->in_len = 0;
    s->in_cap = 0;
}

void session_close(Session *s) {
    if (s->fd >= 0)
        close(s->fd);
    free(s->inbuf);
    session_init(s, -1);
}

int session_fill(Session *s) {
    char tmp[READ_CHUNK];
    ssize_t n = recv(s->fd, tmp, sizeof tmp, MSG_DONTWAIT);

    if (n == 0)
        return -1;
    if (n < 0)
        return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;

    if (s->in_len + (size_t)n > s->in_cap) {
        size_t cap = s->in_cap ? s->in_cap : INITIAL_CAP;
        while (cap < s->in_len + (size_t)n)
            cap *= 2;
        char *bigger = realloc(s->inbuf, cap);
        if (!bigger)
            return -1;
        s->inbuf = bigger;
        s->in_cap = cap;
    }

    memcpy(s->inbuf + s->in_len, tmp, (size_t)n);
    s->in_len += (size_t)n;
    return 0;
}

int session_next(Session *s, msg_hdr_t *hdr, void **payload) {
    const void *inside = NULL;
    *payload = NULL;

    int used = parse_msg(s->inbuf, s->in_len, hdr, &inside);
    if (used <= 0)
        return used;

    if (hdr->len > 0) {
        *payload = malloc(hdr->len);
        if (!*payload)
            return -1;
        memcpy(*payload, inside, hdr->len);
    }

    memmove(s->inbuf, s->inbuf + used, s->in_len - (size_t)used);
    s->in_len -= (size_t)used;
    return 1;
}

int session_send(Session *s, uint32_t type, const void *payload, uint32_t len) {
    return send_msg(s->fd, type, payload, len);
}
