/* net.c */
#include "net.h"
#include "protocol.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>

int discover_scheduler(int disc_port, char *ip_out, size_t ip_len, uint16_t *port_out) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &yes, sizeof yes);
    struct timeval tv = { 2, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    struct sockaddr_in bc = {0}, lo = {0};
    bc.sin_family = lo.sin_family = AF_INET;
    bc.sin_port = lo.sin_port = htons((uint16_t)disc_port);
    bc.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    lo.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   /* scheduler on the same machine */

    for (int attempt = 0; attempt < 3; attempt++) {
        sendto(s, DISCOVERY_REQ_MAGIC, strlen(DISCOVERY_REQ_MAGIC) + 1, 0,
               (struct sockaddr *)&bc, sizeof bc);
        sendto(s, DISCOVERY_REQ_MAGIC, strlen(DISCOVERY_REQ_MAGIC) + 1, 0,
               (struct sockaddr *)&lo, sizeof lo);

        for (;;) {   /* read until a valid reply or the 2 s timeout */
            discovery_reply_t rep;
            struct sockaddr_in from; socklen_t fl = sizeof from;
            ssize_t n = recvfrom(s, &rep, sizeof rep, 0, (struct sockaddr *)&from, &fl);
            if (n < 0) break;                                    /* timeout, next attempt */
            if ((size_t)n != sizeof rep) continue;
            if (strncmp(rep.magic, DISCOVERY_REPLY_MAGIC, sizeof rep.magic) != 0) continue;
            inet_ntop(AF_INET, &from.sin_addr, ip_out, (socklen_t)ip_len);
            *port_out = (uint16_t)rep.tcp_port;
            close(s);
            return 0;
        }
    }
    close(s);
    return -1;
}

int tcp_listen(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY); a.sin_port = htons(port);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(fd, 64) < 0) { close(fd); return -1; }
    return fd;
}

int tcp_connect(const char *ip, uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET; a.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &a.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return -1; }
    return fd;
}

int set_nonblocking(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    return fl < 0 ? -1 : fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

char *read_file(const char *path, size_t *size_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return NULL; }
    char *buf = malloc(sz ? (size_t)sz : 1);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return NULL; }
    fclose(f);
    *size_out = (size_t)sz;
    return buf;
}