#ifndef NET_H
#define NET_H

#include <stdint.h>
#include <stddef.h>
#include "common.h"
#include "../worker/args.h"

int create_udp_socket(int discoveryPort);

int broadcast_discovery(int udp_fd, int discoveryPort, const char *msg,char *scheduler_ip, int *scheduler_port);
   


int connect_to_scheduler(int schedulerPort,char* schedulerIp);

int tcp_listen(uint16_t port);

int set_nonblocking(int fd);

char *read_file(const char *path, size_t *size_out);

#endif