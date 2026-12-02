#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>

#include "connect.h"
#include "common/common.h"
#include "common/net.h"

#define DISCOVERY_ATTEMPTS 3

// Broadcasts the discovery request up to DISCOVERY_ATTEMPTS times.
// Returns 1 and fills ip/port if the scheduler answered, 0 otherwise.
static int discover(int discovery_port, char *ip, size_t ip_size, int *port) {
    printf("[Client] Looking for scheduler via UDP discovery (port %d)...\n",
           discovery_port);

    // ephemeral local port, so the reply never lands on a socket
    // shared with a scheduler running on the same machine
    int udp_fd = create_udp_socket(0);
    if (udp_fd < 0) {
        printf("[Client] Could not create the UDP discovery socket.\n");
        return 0;
    }

    int found = 0;
    for (int attempt = 1; attempt <= DISCOVERY_ATTEMPTS && !found; attempt++) {
        int result = broadcast_discovery(udp_fd, discovery_port,
                                         DISCOVERY_REQ_MAGIC, ip, ip_size, port);
        if (result == 1)
            found = 1;
        else
            printf("[Client] No scheduler reply on attempt %d/%d.\n",
                   attempt, DISCOVERY_ATTEMPTS);
    }

    close(udp_fd);
    return found;
}

int connect_scheduler(const ClientConfig *config) {
    char ip[INET_ADDRSTRLEN] = {0};
    int port = 0;

    if (discover(config->discovery_port, ip, sizeof ip, &port)) {
        printf("[Client] Scheduler found at %s:%d.\n", ip, port);
    } else if (config->scheduler_ip != NULL) {
        safe_strcpy(ip, sizeof ip, config->scheduler_ip);
        port = config->scheduler_port;
        printf("[Client] No discovery reply, using fallback %s:%d\n", ip, port);
    } else {
        printf("[Client] ERROR: discovery failed and no fallback scheduler address was given.\n");
        return -1;
    }

    int fd = connect_to_scheduler(port, ip);
    if (fd < 0) {
        printf("[Client] Unable to connect to scheduler at %s:%d.\n", ip, port);
        return -1;
    }

    printf("[Client] Connected to Scheduler.\n");
    return fd;
}
