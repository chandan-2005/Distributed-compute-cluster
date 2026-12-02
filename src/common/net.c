#include "common/net.h"
#include "common/log.h"
#include "common/protocol.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <errno.h>
#include <limits.h>

#include <sys/socket.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <strings.h>

#include <poll.h>
#include <stdint.h>

#define WAIT_TIME 2000
#define RESPONSE_MAGIC "replying_ip"

int create_udp_socket(int discoveryPort)
{
    struct addrinfo hints;
    struct addrinfo *result = NULL;

    memset(&hints, 0, sizeof(hints));

    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_PASSIVE;

    char port[6];
    snprintf(port, sizeof(port), "%d", discoveryPort);

    int status = getaddrinfo(NULL, port, &hints, &result);

    if (status != 0) {
        log_line("[NETWORK]", "UDP getaddrinfo failed: %s",
                 gai_strerror(status));
        return -1;
    }

    int sockfd = socket(
        result->ai_family,
        result->ai_socktype,
        result->ai_protocol
    );

    if (sockfd < 0) {
        log_line("[NETWORK]", "UDP socket creation failed: %s",
                 strerror(errno));
        freeaddrinfo(result);
        return -1;
    }

    int reuse = 1;

    if (setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR,
                   &reuse, sizeof(reuse)) < 0) {
        log_line("[NETWORK]", "SO_REUSEADDR failed: %s",
                 strerror(errno));
        close(sockfd);
        freeaddrinfo(result);
        return -1;
    }

#ifdef SO_REUSEPORT
    if (setsockopt(sockfd, SOL_SOCKET, SO_REUSEPORT,
                   &reuse, sizeof(reuse)) < 0) {
        log_line("[NETWORK]", "SO_REUSEPORT failed: %s",
                 strerror(errno));
        close(sockfd);
        freeaddrinfo(result);
        return -1;
    }
#endif

    if (bind(sockfd, result->ai_addr, result->ai_addrlen) < 0) {
        log_line("[NETWORK]", "UDP bind failed: %s",
                 strerror(errno));
        close(sockfd);
        freeaddrinfo(result);
        return -1;
    }

    freeaddrinfo(result);

    int broadcast = 1;

    if (setsockopt(sockfd, SOL_SOCKET, SO_BROADCAST,
                   &broadcast, sizeof(broadcast)) < 0) {
        log_line("[NETWORK]", "SO_BROADCAST failed: %s",
                 strerror(errno));
        close(sockfd);
        return -1;
    }

    return sockfd;
}

/*
 * Accepts either reply format:
 *   1. discovery_reply_t from protocol.h  { magic[16]; uint32_t tcp_port; }
 *   2. text "replying_ip|<port>"
 * Returns 0 and sets *port_out on success, -1 if the datagram is not a
 * scheduler reply.  buf must be NUL-terminated at buf[len].
 */
static int parse_discovery_reply(const char *buf, size_t len, int *port_out)
{
    if (len >= sizeof(discovery_reply_t)) {
        discovery_reply_t reply;

        memcpy(&reply, buf, sizeof(reply));
        reply.magic[sizeof(reply.magic) - 1] = '\0';

        if (strcasecmp(reply.magic, DISCOVERY_REPLY_MAGIC) == 0) {
            uint32_t port = reply.tcp_port;

            if (port == 0 || port > 65535)
                port = ntohl(port);   /* sender used network byte order */

            if (port == 0 || port > 65535)
                return -1;

            *port_out = (int)port;
            return 0;
        }
    }

    char copy[1024];

    snprintf(copy, sizeof(copy), "%s", buf);

    char *separator = strchr(copy, '|');

    if (separator == NULL)
        return -1;

    *separator = '\0';

    if (strcasecmp(copy, RESPONSE_MAGIC) != 0)
        return -1;

    char *port_text = separator + 1;

    if (*port_text == '\0')
        return -1;

    char *endptr;
    errno = 0;

    long parsed_port = strtol(port_text, &endptr, 10);

    if (errno != 0 || *endptr != '\0' ||
        parsed_port <= 0 || parsed_port > 65535)
        return -1;

    *port_out = (int)parsed_port;
    return 0;
}

int broadcast_discovery(
    int udp_fd,
    int discoveryPort,
    const char *msg,
    char *scheduler_ip,
    size_t scheduler_ip_size,
    int *scheduler_port)
{
    if (udp_fd < 0 || !msg || !scheduler_ip ||
        scheduler_ip_size == 0 || !scheduler_port ||
        discoveryPort <= 0 || discoveryPort > 65535) {
        return -1;
    }

    struct sockaddr_in broadcast_addr;
    memset(&broadcast_addr, 0, sizeof(broadcast_addr));

    broadcast_addr.sin_family = AF_INET;
    broadcast_addr.sin_port = htons((uint16_t)discoveryPort);
    broadcast_addr.sin_addr.s_addr = INADDR_BROADCAST;

    ssize_t sent = sendto(
        udp_fd,
        msg,
        strlen(msg),
        0,
        (struct sockaddr *)&broadcast_addr,
        sizeof(broadcast_addr)
    );

    if (sent < 0 || (size_t)sent != strlen(msg)) {
        log_line("[NETWORK]", "UDP discovery broadcast failed: %s",
                 sent < 0 ? strerror(errno) : "incomplete datagram");
        return -1;
    }

    struct pollfd pfd;
    pfd.fd = udp_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    for (;;) {
        int ret = poll(&pfd, 1, WAIT_TIME);

        if (ret < 0) {
            if (errno == EINTR)
                continue;

            log_line("[NETWORK]", "UDP discovery poll failed: %s",
                     strerror(errno));
            return -1;
        }

        if (ret == 0)
            return 0;  /* No scheduler response. */

        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            log_line("[NETWORK]", "UDP discovery socket error");
            return -1;
        }

        if (!(pfd.revents & POLLIN))
            continue;

        char buffer[1024];

        struct sockaddr_in scheduler_addr;
        memset(&scheduler_addr, 0, sizeof(scheduler_addr));

        socklen_t scheduler_len = sizeof(scheduler_addr);

        ssize_t n = recvfrom(
            udp_fd,
            buffer,
            sizeof(buffer) - 1,
            0,
            (struct sockaddr *)&scheduler_addr,
            &scheduler_len
        );

        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN ||
                errno == EWOULDBLOCK)
                continue;

            log_line("[NETWORK]", "UDP recvfrom failed: %s",
                     strerror(errno));
            return -1;
        }

        buffer[n] = '\0';

        int parsed_port;

        if (parse_discovery_reply(buffer, (size_t)n, &parsed_port) < 0)
            continue;

        char ip_buffer[INET_ADDRSTRLEN];

        if (inet_ntop(AF_INET, &scheduler_addr.sin_addr,
                      ip_buffer, sizeof(ip_buffer)) == NULL) {
            log_line("[NETWORK]", "Could not convert scheduler IP");
            return -1;
        }

        int written = snprintf(
            scheduler_ip,
            scheduler_ip_size,
            "%s",
            ip_buffer
        );

        if (written < 0 || (size_t)written >= scheduler_ip_size)
            return -1;

        *scheduler_port = parsed_port;

        return 1;
    }
}

int connect_to_scheduler(int schedulerPort, char *schedulerIp)
{
    if (!schedulerIp || schedulerPort <= 0 ||
        schedulerPort > 65535)
        return -1;

    struct addrinfo hints;
    struct addrinfo *result = NULL;

    memset(&hints, 0, sizeof(hints));

    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    char port_str[6];
    snprintf(port_str, sizeof(port_str), "%d", schedulerPort);

    int status = getaddrinfo(
        schedulerIp,
        port_str,
        &hints,
        &result
    );

    if (status != 0) {
        log_line("[NETWORK]", "TCP getaddrinfo failed: %s",
                 gai_strerror(status));
        return -1;
    }

    int sockfd = socket(
        result->ai_family,
        result->ai_socktype,
        result->ai_protocol
    );

    if (sockfd < 0) {
        log_line("[NETWORK]", "TCP socket creation failed: %s",
                 strerror(errno));
        freeaddrinfo(result);
        return -1;
    }

    if (connect(sockfd, result->ai_addr, result->ai_addrlen) < 0) {
        log_line("[NETWORK]", "TCP connection to %s:%d failed: %s",
                 schedulerIp, schedulerPort, strerror(errno));

        close(sockfd);
        freeaddrinfo(result);
        return -1;
    }

    freeaddrinfo(result);
    return sockfd;
}

int set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);

    if (flags < 0)
        return -1;

    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

char *read_file(const char *path, size_t *size_out)
{
    if (!path || !size_out)
        return NULL;

    FILE *f = fopen(path, "rb");

    if (!f)
        return NULL;

    //a directory seeks to a huge "size", only regular files are programs
    struct stat st;

    if (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode)) {
        fclose(f);
        return NULL;
    }

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }

    long size = ftell(f);

    if (size < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }

    char *buffer = malloc(size > 0 ? (size_t)size : 1);

    if (!buffer) {
        fclose(f);
        return NULL;
    }

    if (fread(buffer, 1, (size_t)size, f) != (size_t)size) {
        free(buffer);
        fclose(f);
        return NULL;
    }

    fclose(f);
    *size_out = (size_t)size;

    return buffer;
}
int tcp_listen(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(fd, 64) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}