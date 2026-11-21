#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <arpa/inet.h>

#include "args.h"
#include "job.h"
#include "discovery.h"
#include "../common/protocol.h"
#include "../common/common.h"
#include "../common/net.h"
#include "../common/log.h"

#define ATTEMPTS 3
#define REGISTER_TIMEOUT_MS 5000

/*
 * Sends MSG_W_REGISTER and waits for MSG_S_REGISTER_OK, which carries
 * the worker ID chosen by the scheduler.
 */
static int registration(int tcp_fd,
                        const WorkerConfig *config,
                        WorkerState *worker)
{
    register_req_t request;

    request.cores  = (uint32_t)config->cores;
    request.ram_mb = (uint32_t)config->ram_mb;
    request.gpu    = (uint32_t)config->gpu;

    if (send_msg(tcp_fd, MSG_W_REGISTER,
                 &request, sizeof(request)) < 0) {
        log_worker(-1, "Registration failed: %s", strerror(errno));
        return -1;
    }

    struct pollfd pfd;
    pfd.fd = tcp_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    int ready;

    do {
        ready = poll(&pfd, 1, REGISTER_TIMEOUT_MS);
    } while (ready < 0 && errno == EINTR);

    if (ready <= 0) {
        log_worker(-1, "Scheduler did not answer the registration");
        return -1;
    }

    msg_hdr_t hdr;
    void *payload = NULL;

    if (recv_msg(tcp_fd, &hdr, &payload) < 0) {
        log_worker(-1, "Scheduler closed connection during registration");
        return -1;
    }

    if (hdr.type != MSG_S_REGISTER_OK ||
        hdr.len != sizeof(register_ok_t)) {
        log_worker(-1, "Unexpected reply to registration (type %u)",
                   hdr.type);
        free(payload);
        return -1;
    }

    register_ok_t ok;

    memcpy(&ok, payload, sizeof(ok));
    free(payload);

    worker->worker_id = (int)ok.worker_id;

    log_worker(worker->worker_id,
               "Registered successfully. ID: %d. Capacity: "
               "%d Cores, %dMB RAM, %d GPU.",
               worker->worker_id,
               config->cores,
               config->ram_mb,
               config->gpu);

    return 0;
}

int discovery(WorkerConfig *config, WorkerState *worker)
{
    if (config == NULL || worker == NULL)
        return -1;

    worker->worker_id = -1;   /* logs carry no ID before registration */

    char discovered_ip[INET_ADDRSTRLEN] = {0};
    int discovered_port = 0;

    char *scheduler_ip = NULL;
    int scheduler_port = 0;

    int found = 0;

    /*
     * STEP 1: Always attempt UDP discovery first.
     */

    log_worker(-1,
               "Looking for scheduler via UDP discovery (port %d)...",
               config->discovery_port);

    /*
     * The worker's own socket uses an ephemeral port (0): the request is
     * still broadcast TO the discovery port, but the scheduler's reply
     * comes back to a port nobody else shares.  Binding the worker to the
     * discovery port itself could let it steal (or receive its own)
     * datagrams when it runs on the scheduler's machine.
     */
    int udp_fd = create_udp_socket(0);

    if (udp_fd >= 0) {

        for (int attempt = 1; attempt <= ATTEMPTS; attempt++) {

            log_worker(-1,
                       "UDP discovery attempt %d/%d",
                       attempt,
                       ATTEMPTS);

            int result = broadcast_discovery(
                udp_fd,
                config->discovery_port,
                DISCOVERY_REQ_MAGIC,
                discovered_ip,
                sizeof(discovered_ip),
                &discovered_port
            );

            if (result == 1) {
                found = 1;
                break;
            }

            if (result < 0) {
                log_worker(-1,
                           "UDP discovery attempt %d failed",
                           attempt);
            } else {
                log_worker(-1,
                           "No scheduler response on attempt %d",
                           attempt);
            }
        }

        close(udp_fd);
    } else {
        log_worker(-1,
                   "Unable to create UDP discovery socket: %s",
                   strerror(errno));
    }

    /*
     * STEP 2: Use discovered address if successful.
     */

    if (found) {

        scheduler_ip = discovered_ip;
        scheduler_port = discovered_port;

        log_worker(-1,
                   "Scheduler found at %s:%d.",
                   scheduler_ip,
                   scheduler_port);
    }

    /*
     * STEP 3: Otherwise use command-line fallback.
     */

    else {

        if (config->scheduler_ip == NULL ||
            config->scheduler_ip[0] == '\0' ||
            config->scheduler_port <= 0 ||
            config->scheduler_port > 65535) {

            log_worker(-1,
                       "ERROR: Discovery failed and no fallback "
                       "scheduler address was provided");

            return -1;
        }

        scheduler_ip = config->scheduler_ip;
        scheduler_port = config->scheduler_port;

        log_worker(-1,
                   "No discovery reply, using fallback %s:%d",
                   scheduler_ip,
                   scheduler_port);
    }

    /*
     * STEP 4: Establish TCP connection.
     */

    log_worker(-1,
               "Connecting to scheduler at %s:%d...",
               scheduler_ip,
               scheduler_port);

    int tcp_fd = connect_to_scheduler(
        scheduler_port,
        scheduler_ip
    );

    if (tcp_fd < 0) {

        log_worker(-1,
                   "Unable to connect to scheduler at %s:%d",
                   scheduler_ip,
                   scheduler_port);

        return -1;
    }

    /* Jobs forked later must not inherit the scheduler connection. */
    fcntl(tcp_fd, F_SETFD, FD_CLOEXEC);

    /*
     * STEP 5: Register worker resources and obtain the worker ID.
     */

    if (registration(tcp_fd, config, worker) < 0) {
        close(tcp_fd);
        return -1;
    }

    worker->scheduler_fd = tcp_fd;

    return tcp_fd;
}