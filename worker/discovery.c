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

int registration(int tcp_fd, const WorkerConfig *config)
{
    char specifications[1024] = {0};

    int length = snprintf(
        specifications,
        sizeof(specifications),
        "%d %d %d",
        config->cores,
        config->ram_mb,
        config->gpu
    );

    if (length < 0 || length >= sizeof(specifications))
        return -1;

    int sent = 0;

    while (sent < length)
    {
        int n = send(tcp_fd, specifications + sent,
                     length - sent, 0);

        if (n <= 0)
            return -1;

        sent += n;
    }

    return 1;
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
                DISCOVERY_REQUEST,config->scheduler_ip,&config->scheduler_port) > 0)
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

    int st = registration(tcp_fd,config);

    if (st == -1)
    {
        perror("send");
        close(tcp_fd);
        return;
    }

    create_job_listener(tcp_fd);

    close(tcp_fd);
}
