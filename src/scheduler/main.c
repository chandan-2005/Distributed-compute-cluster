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
#include "common/common.h"
#include "common/net.h"
#include "state.h"
#include "conn.h"
#include "jobs.h"
#include "schedule.h"
#include "cron.h"


static int udp_fd = -1, listen_fd = -1;
static uint16_t tcp_port;


static int open_discovery(int port) 
{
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
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) 
    { 
        close(fd); 
        return -1; 
    }
    return fd;
}

static void handle_discovery(void) 
{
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

int main(int argc, char **argv) 
{
    signal(SIGPIPE, SIG_IGN);
    if (argc < 3) 
    {
        fprintf(stderr, "Usage: %s <port> <FIFO|PRIORITY> [-discovery-port <port>]\n", argv[0]);
        return 1;
    }
    int port = atoi(argv[1]);
    const char *algo = argv[2];
    int disc_port = DEFAULT_DISCOVERY_PORT;
    if (strcmp(algo, "FIFO") && strcmp(algo, "PRIORITY")) 
    {
        fprintf(stderr, "Algorithm must be FIFO or PRIORITY\n");
        return 1;
    }
    char *end;
    long p = strtol(argv[1], &end, 10);
    if (*end || p <= 0 || p > 65535) 
    { 
        fprintf(stderr, "Bad port\n"); 
        return 1; 
    }
    port = (int)p;
    for (int i = 3; i < argc; i++) 
    {
        if (!strcmp(argv[i], "-discovery-port") && i + 1 < argc) 
        {
            long d = strtol(argv[++i], &end, 10);
            if (*end || d <= 0 || d > 65535) 
            {
                fprintf(stderr, "Bad discovery port\n");
                return 1;
            }
            disc_port = (int)d;
        } 
        else 
        {
            fprintf(stderr, "Usage: %s <port> <FIFO|PRIORITY> [-discovery-port <port>]\n", argv[0]);
            return 1;
        }
    }

    sched_use_priority = !strcmp(algo, "PRIORITY");
    tcp_port = (uint16_t)port;
    listen_fd = tcp_listen(tcp_port);
    if (listen_fd < 0) { perror("listen"); return 1; }
    udp_fd = open_discovery(disc_port);
    if (udp_fd < 0) { perror("discovery bind"); return 1; }

    log_line("[SCHEDULER]", "Started on port %d. Algorithm: %s", port, algo);
    log_line("[SCHEDULER]", "Discovery responder listening on UDP port %d.", disc_port);
    log_line("[SCHEDULER]", "Listening for incoming connections...");
    conn_init();     
                              

    for (;;) 
    {
        struct pollfd pfds[2 + MAX_CONNS];
        int map[2 + MAX_CONNS];                /* pfds index -> conn slot */
        int n = 0;
        pfds[n++] = (struct pollfd){ listen_fd, POLLIN, 0 };
        pfds[n++] = (struct pollfd){ udp_fd,    POLLIN, 0 };
        for (int i = 0; i < MAX_CONNS; i++) 
        {
            if (conns[i].fd < 0) continue;
            short ev = POLLIN;
            if (conns[i].out_sent < conns[i].out_len) ev |= POLLOUT;
            map[n] = i;
            pfds[n++] = (struct pollfd){ conns[i].fd, ev, 0 };
        }
        int r = poll(pfds, n, 500);
        if (r < 0 && errno != EINTR) 
        { 
            perror("poll"); 
            break; 
        }
        if (r > 0) 
        {
            if (pfds[1].revents & POLLIN) handle_discovery();
            if (pfds[0].revents & POLLIN) conn_accept(listen_fd);
            for (int k = 2; k < n; k++) 
            {
                int i = map[k];
                if (conns[i].fd < 0) continue;
                if (pfds[k].revents & (POLLERR | POLLNVAL)) { conn_close(i, "socket error"); continue; }
                if (pfds[k].revents & (POLLIN | POLLHUP)) conn_on_readable(i);
                if (conns[i].fd >= 0 && (pfds[k].revents & POLLOUT)) conn_on_writable(i);
            }
        }

        /* flush replies queued this round without waiting a full tick */
        for (int i = 0; i < MAX_CONNS; i++)
            if (conns[i].fd >= 0 && conns[i].out_sent < conns[i].out_len)
                conn_on_writable(i);

        sched_check_workers();   /* SUSPECTED / DEAD from missed heartbeats */
        cron_tick();             /* inject due cron copies */
        schedule_pass();
    }
    
    return 0;
}