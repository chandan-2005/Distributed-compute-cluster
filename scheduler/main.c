#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <poll.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "common.h"
#include "net.h"
#include "state.h"

static int udp_fd = -1, listen_fd = -1;
static uint16_t tcp_port;

static int open_discovery(int port) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof yes);
#endif
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return -1; }
    return fd;
}

static void handle_discovery(void) {
    char buf[64];
    struct sockaddr_in from; socklen_t fl = sizeof from;
    ssize_t n = recvfrom(udp_fd, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
    if (n <= 0) return;
    if (strncmp(buf, DISCOVERY_REQ_MAGIC, strlen(DISCOVERY_REQ_MAGIC)) != 0) return;
    discovery_reply_t rep;
    memset(&rep, 0, sizeof rep);
    safe_strcpy(rep.magic, sizeof rep.magic, DISCOVERY_REPLY_MAGIC);
    rep.tcp_port = tcp_port;
    sendto(udp_fd, &rep, sizeof rep, 0, (struct sockaddr *)&from, fl);
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <port> <FIFO|PRIORITY> [-discovery-port <port>]\n", argv[0]);
        return 1;
    }
    int port = atoi(argv[1]);
    const char *algo = argv[2];
    int disc_port = DEFAULT_DISCOVERY_PORT;
    if (strcmp(algo, "FIFO") && strcmp(algo, "PRIORITY")) {
        fprintf(stderr, "Algorithm must be FIFO or PRIORITY\n");
        return 1;
    }
    for (int i = 3; i + 1 < argc; i++)
        if (!strcmp(argv[i], "-discovery-port")) disc_port = atoi(argv[++i]);
    if (port <= 0 || port > 65535) { fprintf(stderr, "Bad port\n"); return 1; }

    tcp_port = (uint16_t)port;
    listen_fd = tcp_listen(tcp_port);
    if (listen_fd < 0) { perror("listen"); return 1; }
    udp_fd = open_discovery(disc_port);
    if (udp_fd < 0) { perror("discovery bind"); return 1; }

    log_line("SCHEDULER", "Started on port %d. Algorithm: %s", port, algo);
    log_line("SCHEDULER", "Discovery responder listening on UDP port %d.", disc_port);
    log_line("SCHEDULER", "Listening for incoming connections...");

    for (;;) {
        struct pollfd pfds[2] = {
            { listen_fd, POLLIN, 0 },
            { udp_fd,    POLLIN, 0 },
        };
        int r = poll(pfds, 2, 500);          /* 500 ms tick */
        if (r < 0 && errno != EINTR) { perror("poll"); break; }
        if (pfds[1].revents & POLLIN) handle_discovery();
        if (pfds[0].revents & POLLIN) {
            int c = accept(listen_fd, NULL, NULL);
            if (c >= 0) {
                log_line("SCHEDULER", "New connection (fd %d)", c);
                close(c);   /* TODO: register in the conn table (step 3) */
            }
        }
        /* TODO: scheduling pass, heartbeat checks, cron timers each tick */
    }
    return 0;
}