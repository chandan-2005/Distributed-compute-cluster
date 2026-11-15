#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <netdb.h>
#include <unistd.h>
#include <time.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <termios.h>
#include <stdarg.h>
#include <poll.h>
#include <ctype.h>
#include <errno.h>

#include "args.h"
#include "discovery.h"
#include "../common/common.h"
#include "../common/net.h"


#define DISCOVERY_REQUEST "WORKER_DISCOVER"
#define ATTEMPTS 3
#define WAIT_TIME 2

int registration(int tcp_fd)
{
    char specifications[1024];

    // create specifications message
    //set correct length
    int length = 1024;
    int sent = 0;

    while (sent < length)
    {
        int n = send(tcp_fd, specifications + sent, length - sent, 0);

        if (n <= 0)
            return -1;

        sent = sent + n;
    }

    return 1;
}

void create_job_listener(int tcp_fd)
{
    char buffer[1024];

    // should handle receiving entire message
    ssize_t n = recv(tcp_fd, buffer, sizeof(buffer) - 1, 0);

    if (n > 0)
    {
        buffer[n] = '\0';
        printf("Received: %s\n", buffer);
    }
    else if (n == 0)
    {
        printf("Scheduler disconnected\n");
    }
    else
    {
        perror("recv");
    }
}

void discovery(WorkerConfig *config)
{
    int udp_fd = create_udp_socket(config->discovery_port);

    if (udp_fd < 0)
        return;

    int isBroadcasted = 0;

    for (int i = 0; i < ATTEMPTS; i++)
    {
        if (broadcast_discovery(
                udp_fd,
                config->discovery_port,
                DISCOVERY_REQUEST) > 0)
        {
            isBroadcasted = 1;
            break;
        }
    }

    if (!isBroadcasted)
    {
        // fallback
        close(udp_fd);
        return;
    }

    close(udp_fd);

    int tcp_fd = connect_to_scheduler(
        config->scheduler_port,config->scheduler_ip
    );

    if (tcp_fd < 0)
        return;

    int st = registration(tcp_fd);

    if (st == -1)
    {
        perror("send");
        close(tcp_fd);
        return;
    }

    create_job_listener(tcp_fd);

    close(tcp_fd);
}
