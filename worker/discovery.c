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

#include <args.h>
#include <discovery.h>

#ifndef SO_REUSEPORT
#define SO_REUSEPORT 0x0F
#endif
#define DISCOVERY_REQUEST "WORKER_DISCOVER"
#define ATTEMPTS 3
#define WAIT_TIME 2

int create_udp_socket(WorkerConfig *config)
{
    struct addrinfo hints;
    struct addrinfo *result;

    memset(&hints, 0, sizeof(hints));

    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_PASSIVE;
    int status = getaddrinfo(
        NULL,
        config->discovery_port,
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
    int  flags = fctnl(sockfd,F_GETFL,0);
    if (flags == -1) {
        perror("fcntl get");
        close(sockfd);
        freeaddrinfo(result);
        return 1;
    }
    if(fcntl(sockfd,F_SETFL,flags | O_NONBLOCK) == -1){
        perror("fcntl set");
        close(sockfd);
        freeaddrinfo(result);
        return 1;
    }
   */

    return sockfd;
}
int broadcast_discovery(int udp_fd, WorkerConfig *config)
{
    struct sockaddr_in broadcast_addr;
    memset(&broadcast_addr, 0, sizeof(broadcast_addr));

    broadcast_addr.sin_family = AF_INET;
    broadcast_addr.sin_port = htons(config->discovery_port);
    broadcast_addr.sin_addr.s_addr = INADDR_BROADCAST;

    ssize_t sent = sendto(udp_fd, DISCOVERY_REQUEST, strlen(DISCOVERY_REQUEST), 0, &broadcast_addr, sizeof(broadcast_addr));
    if (sent < 0)
    {
        perror("sendto");
    }
    char buffer[1024];
    socklen_t scheduler_addr;
    socklen_t scheduler_len = sizeof(scheduler_addr);
    struct pollfd pfd;
    pfd.fd = udp_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    int ret = poll(&pfd, 1, WAIT_TIME);
    if (ret < 0)
    {
        if (errno == EINTR)
        {
            // poll interupted by signal
            return 0;
        }
        perror("poll");
        close(udp_fd);
        return -1;
    }
    if (ret == 0)
    {
        // No scheduler response within timeout
        return -1;
    }

    if (pfd.revents & POLLIN)
    {
        ssize_t n = recvfrom(udp_fd, buffer, sizeof(buffer) - 1, 0, &scheduler_addr, &scheduler_len);

        if (n < 0)
        {
            perror("recvfrom");
            close(udp_fd);
            return -1;
        }
        buffer[n] = '\0';
    }
    // decode and store addr
}

int create_tcp_socket()
{
    struct addrinfo hints;
    struct addrinfo *result;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    int ip, port;
    int status = getaddrinfo(ip, port, &hints, &result);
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

    return -1;
}
int registration(int tcp_fd)
{

    char specifications[1024];

    // create specifications message
    int length;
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
    

    //should handle recieving entire message
    ssize_t n = recv(tcp_fd, buffer, sizeof(buffer) - 1, 0);

    if (n > 0)
    {
        buffer[n] = '\0';
        printf("Received: %s\n", buffer);
    }
    else if (n == 0)
    {
        printf("Scheduler  disconnected\n");
    }
    else
    {
        perror("recv");
    }
}

void discovery(WorkerConfig *config)
{

    int udp_fd = create_udp_socket(&config);
    int isBroadcasted = 0;
    for (int i = 0; i < ATTEMPTS; i++)
    {
        if (broadcast_discovery(udp_fd, &config) > 0)
        {
            isBroadcasted = 1;
            break;
        }
    }
    if (!isBroadcasted)
    {
        // fallback
    }
    int tcp_fd = create_tcp_socket();
    int st = registration(tcp_fd);
    if (st == -1)
    {
        perror("send");
    }
    create_job_listener(tcp_fd);
}