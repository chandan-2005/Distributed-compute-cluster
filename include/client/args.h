#ifndef CLIENT_ARGS_H
#define CLIENT_ARGS_H

#include "common/protocol.h"

typedef struct {
    char *scheduler_ip;
    int scheduler_port;
    char username[MAX_USERNAME_LEN];
    int user_set;
    int discovery_port;
} ClientConfig;

// returns 0 on success, -1 after printing a message to stderr
int parse_arguments(int argc, char *argv[], ClientConfig *config);

#endif
