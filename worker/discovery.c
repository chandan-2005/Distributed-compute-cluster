#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <arpa/inet.h>

#include "args.h"
#include "job.h"
#include "discovery.h"
#include "../common/common.h"
#include "../common/net.h"
#include "../common/log.h"

#define DISCOVERY_REQUEST "WORKER_DISCOVER"
#define ATTEMPTS 3

static int registration(int tcp_fd, const WorkerConfig *config)
{
    char specifications[1024];

    int length = snprintf(
        specifications,
        sizeof(specifications),
        "%d %d %d",
        config->cores,
        config->ram_mb,
        config->gpu
    );

    if (length < 0 || (size_t)length >= sizeof(specifications)) {
        log_line("[WORKER]", "Registration specifications are too large");
        return -1;
    }

    size_t sent = 0;

    while (sent < (size_t)length) {
        ssize_t n = send(
            tcp_fd,
            specifications + sent,
            (size_t)length - sent,
            0
        );

        if (n < 0) {
            if (errno == EINTR)
                continue;

            log_line("[WORKER]", "Registration send failed: %s",
                     strerror(errno));
            return -1;
        }

        if (n == 0) {
            log_line("[WORKER]", "Scheduler closed connection during registration");
            return -1;
        }

        sent += (size_t)n;
    }

    return 0;
}

int discovery(WorkerConfig *config, WorkerState *worker)
{
    if (!config || !worker)
        return -1;

    /*
     * Preserve the configured scheduler address.
     * It is used if UDP discovery does not find a scheduler.
     */
    char discovered_ip[INET_ADDRSTRLEN] = {0};
    int discovered_port = 0;

    char *scheduler_ip = config->scheduler_ip;
    int scheduler_port = config->scheduler_port;

    int udp_fd = create_udp_socket(config->discovery_port);

    int found = 0;

    if (udp_fd >= 0) {
        for (int attempt = 1; attempt <= ATTEMPTS; attempt++) {
            int result = broadcast_discovery(
                udp_fd,
                config->discovery_port,
                DISCOVERY_REQUEST,
                discovered_ip,
                sizeof(discovered_ip),
                &discovered_port
            );

            if (result == 1) {
                found = 1;
                break;
            }

            log_line(
                "[WORKER]",
                "UDP discovery attempt %d/%d failed",
                attempt,
                ATTEMPTS
            );
        }

        close(udp_fd);
    } else {
        log_line("[WORKER]", "Could not create UDP discovery socket");
    }

    if (found) {
        scheduler_ip = discovered_ip;
        scheduler_port = discovered_port;

        log_line(
            "[WORKER]",
            "Scheduler found via UDP at %s:%d",
            scheduler_ip,
            scheduler_port
        );
    } else {
        /*
         * Fallback to the scheduler address supplied in
         * the worker configuration.
         */
        if (scheduler_ip == NULL || scheduler_ip[0] == '\0' ||
            scheduler_port <= 0 || scheduler_port > 65535) {
            log_line(
                "[WORKER]",
                "UDP discovery failed and no valid fallback address was provided"
            );
            return -1;
        }

        log_line(
            "[WORKER]",
            "UDP discovery failed; falling back to configured address %s:%d",
            scheduler_ip,
            scheduler_port
        );
    }

    int tcp_fd = connect_to_scheduler(scheduler_port, scheduler_ip);

    if (tcp_fd < 0) {
        log_line(
            "[WORKER]",
            "Unable to connect to scheduler at %s:%d",
            scheduler_ip,
            scheduler_port
        );
        return -1;
    }

    log_line(
        "[WORKER]",
        "Connected to scheduler at %s:%d",
        scheduler_ip,
        scheduler_port
    );

    if (registration(tcp_fd, config) < 0) {
        close(tcp_fd);
        return -1;
    }

    log_line("[WORKER]", "Registration specifications sent successfully");

    worker->scheduler_fd = tcp_fd;

    return tcp_fd;
}
