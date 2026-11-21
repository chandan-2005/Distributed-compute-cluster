#ifndef NET_H
#define NET_H

#include <stdint.h>
#include <stddef.h>

int create_udp_socket(int discoveryPort);

int broadcast_discovery(
    int udp_fd,
    int discoveryPort,
    const char *msg,
    char *scheduler_ip,
    size_t scheduler_ip_size,
    int *scheduler_port
);

int connect_to_scheduler(int schedulerPort, char *schedulerIp);

int set_nonblocking(int fd);
int tcp_listen(uint16_t port);
char *read_file(const char *path, size_t *size_out);

#endif
