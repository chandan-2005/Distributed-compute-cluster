/* net.c */
#include "net.h"
#include "protocol.h"
#include "../worker/args.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#include <sys/socket.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

#include <poll.h>
#include <stdint.h>

#define WAIT_TIME 2000
#define scheduler_response_length 18

int create_udp_socket(int discoveryPort)
{
    struct addrinfo hints;
    struct addrinfo *result;

    memset(&hints, 0, sizeof(hints));

    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_PASSIVE;

    char port[6];
    snprintf(port, sizeof(port), "%d", discoveryPort);

    int status = getaddrinfo(
        NULL,
        port,
        &hints,
        &result);

    if (status != 0)
    {
        fprintf(
            stderr,
            "getaddrinfo : %s\n",
            gai_strerror(status));
        return -1;
    }

    int sockfd = socket(
        result->ai_family,
        result->ai_socktype,
        result->ai_protocol);

    if (sockfd < 0)
    {
        perror("socket");
        freeaddrinfo(result);
        return -1;
    }

    int reuse = 1;

    // SOL_SOCKET : which level does it belong?
    if (setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0)
    {
        perror("setsockopt SO_REUSEADDR");
        close(sockfd);
        freeaddrinfo(result);
        return -1;
    }

#ifdef SO_REUSEPORT
    setsockopt(sockfd, SOL_SOCKET, SO_REUSEPORT, &reuse, sizeof(reuse));
#endif

    if (bind(sockfd, result->ai_addr, result->ai_addrlen) < 0)
    {
        perror("bind");
        close(sockfd);
        freeaddrinfo(result);
        return -1;
    }

    freeaddrinfo(result);

    int broadcast = 1;

    if (setsockopt(sockfd, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast)) < 0)
    {
        perror("setsockopt");
        close(sockfd);
        return -1;
    }

    /*
    int  flags = fcntl(sockfd,F_GETFL,0);
    if (flags == -1) {
        perror("fcntl get");
        close(sockfd);
        return 1;
    }
    if(fcntl(sockfd,F_SETFL,flags | O_NONBLOCK) == -1){
        perror("fcntl set");
        close(sockfd);
        return 1;
    }
    */

    return sockfd;
}

int broadcast_discovery(int udp_fd, int discoveryPort, const char *msg, char *scheduler_ip, int *scheduler_port)
{
    struct sockaddr_in broadcast_addr;
    memset(&broadcast_addr, 0, sizeof(broadcast_addr));

    broadcast_addr.sin_family = AF_INET;
    broadcast_addr.sin_port = htons(discoveryPort);
    broadcast_addr.sin_addr.s_addr = INADDR_BROADCAST;

    ssize_t sent = sendto(
        udp_fd,
        msg,
        strlen(msg),
        0,
        (struct sockaddr *)&broadcast_addr,
        sizeof(broadcast_addr));

    if (sent < 0)
    {
        perror("sendto");
        return -1;
    }

    char buffer[1024];

    struct sockaddr_in scheduler_addr;
    socklen_t scheduler_len = sizeof(scheduler_addr);

    struct pollfd pfd;
    pfd.fd = udp_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int total = 0;
    while (total < scheduler_response_length)
    {

        int ret = poll(&pfd, 1, WAIT_TIME);

        if (ret < 0)
        {
            if (errno == EINTR)
            {
                // poll interrupted by signal
                return 0;
            }

            perror("poll");
            return -1;
        }

        if (ret == 0)
        {
            // No scheduler response within timeout
            return -1;
        }

        if (pfd.revents & POLLIN)
        {
            ssize_t n = recvfrom(
                udp_fd,
                buffer,
                sizeof(buffer) - 1,
                0,
                (struct sockaddr *)&scheduler_addr,
                &scheduler_len);

            if (n < 0)
            {
                perror("recvfrom");
                return -1;
            }

            total = total + n;
        }
        buffer[scheduler_response_length] = '\0';

        // decode and store addr
        char *sep = strchr(buffer, '|');

        if (sep == NULL)
        {
            // Invalid message
            return;
        }
        *sep = '\0';
        *scheduler_ip = inet_ntoa(scheduler_addr.sin_addr);
        if (strcmp(buffer, "replying_ip") != 0)
        {
            // Magic word verification failed
            return;
        }

        *scheduler_port = atoi(sep + 1);
    }

    return 1;
}

int connect_to_scheduler(int schedulerPort, char *schedulerIp)
{
    struct addrinfo hints;
    struct addrinfo *result;

    memset(&hints, 0, sizeof(hints));

    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    char port_str[6];
    snprintf(port_str, sizeof(port_str), "%d", schedulerPort);

    int status = getaddrinfo(
        schedulerIp,
        port_str,
        &hints,
        &result);

    if (status != 0)
    {
        fprintf(
            stderr,
            "getaddrinfo: %s\n",
            gai_strerror(status));

        return -1;
    }

    int sockfd = socket(
        result->ai_family,
        result->ai_socktype,
        result->ai_protocol);

    if (sockfd < 0)
    {
        perror("socket");
        freeaddrinfo(result);
        return -1;
    }

    if (connect(sockfd, result->ai_addr, result->ai_addrlen) < 0)
    {
        perror("connect");

        close(sockfd);
        freeaddrinfo(result);

        return -1;
    }

    freeaddrinfo(result);

    return sockfd;
}

int tcp_listen(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;

    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);

    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);

    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(fd, 64) < 0)
    {
        close(fd);
        return -1;
    }

    return fd;
}

int set_nonblocking(int fd)
{
    int fl = fcntl(fd, F_GETFL, 0);
    return fl < 0 ? -1 : fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

char *read_file(const char *path, size_t *size_out)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;

    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (sz < 0)
    {
        fclose(f);
        return NULL;
    }

    char *buf = malloc(sz ? (size_t)sz : 1);

    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz)
    {
        free(buf);
        fclose(f);
        return NULL;
    }

    fclose(f);
    *size_out = (size_t)sz;

    return buf;
}
