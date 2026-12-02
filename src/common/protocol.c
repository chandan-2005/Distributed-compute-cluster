#include "common/protocol.h"
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>


int read_full(int fd, void *buf, size_t n) {
    char *p = buf;
    while (n > 0) {
        ssize_t r = read(fd, p, n);
        if (r == 0) return -1;                 /* peer closed */
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        p += r; n -= r;
    }
    return 0;
}

int write_full(int fd, const void *buf, size_t n) {
    const char *p = buf;
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        p += w; n -= w;
    }
    return 0;
}

int send_msg(int fd, uint32_t type, const void *payload, uint32_t len) {
    msg_hdr_t h = { type, len };
    if (write_full(fd, &h, sizeof h) < 0) return -1;
    return len ? write_full(fd, payload, len) : 0;
}

int recv_msg(int fd, msg_hdr_t *hdr, void **payload) {
    if (read_full(fd, hdr, sizeof *hdr) < 0) return -1;
    *payload = NULL;
    if (hdr->len > MAX_PAYLOAD_BYTES) return -1;
    if (hdr->len) {
        *payload = malloc(hdr->len);
        if (!*payload || read_full(fd, *payload, hdr->len) < 0) {
            free(*payload); *payload = NULL; return -1;
        }
    }
    return 0;
}

int send_msg2(int fd, uint32_t type,
              const void *a, uint32_t alen,
              const void *b, uint32_t blen) {
    msg_hdr_t h = { type, alen + blen };
    if (write_full(fd, &h, sizeof h) < 0) return -1;
    if (alen && write_full(fd, a, alen) < 0) return -1;
    if (blen && write_full(fd, b, blen) < 0) return -1;
    return 0;
}

int parse_msg(const char *buf, size_t len, msg_hdr_t *hdr, const void **payload) {
    if (len < sizeof(msg_hdr_t)) return 0;
    memcpy(hdr, buf, sizeof *hdr);
    if (hdr->len > MAX_PAYLOAD_BYTES) return -1;
    size_t total = sizeof *hdr + hdr->len;
    if (len < total) return 0;
    *payload = hdr->len ? buf + sizeof *hdr : NULL;
    return (int)total;
}