#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <errno.h>

#include "args.h"
#include "common/common.h"

#define USAGE \
    "Usage: ./client [<scheduler_ip> <scheduler_port>] [-user <username>] " \
    "[-discovery-port <port>]\n"

static int parse_port(const char *value, int *result) {
    if (!value || !*value || !result)
        return -1;

    char *endptr;
    errno = 0;
    long parsed = strtol(value, &endptr, 10);

    if (errno != 0 || *endptr != '\0' || parsed < 1 || parsed > 65535)
        return -1;

    *result = (int)parsed;
    return 0;
}

int parse_arguments(int argc, char *argv[], ClientConfig *config) {
    if (!config)
        return -1;

    config->scheduler_ip = NULL;
    config->scheduler_port = 0;
    config->username[0] = '\0';
    config->user_set = 0;
    config->discovery_port = DEFAULT_DISCOVERY_PORT;

    int i = 1;

    // optional fallback address: the first two arguments, if the first
    // one is not a flag
    if (i < argc && argv[i][0] != '-') {
        if (i + 1 >= argc || parse_port(argv[i + 1], &config->scheduler_port) < 0) {
            fprintf(stderr, "Invalid or missing scheduler port\n" USAGE);
            return -1;
        }
        config->scheduler_ip = argv[i];
        i += 2;
    }

    for (; i < argc; i++) {
        if (strcmp(argv[i], "-user") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Missing value for -user\n" USAGE);
                return -1;
            }
            i++;
            if (!valid_username(argv[i])) {
                fprintf(stderr,
                        "Invalid username '%s': use 1 to 31 letters, digits, '_', '-' or '.'\n",
                        argv[i]);
                return -1;
            }
            safe_strcpy(config->username, sizeof config->username, argv[i]);
            config->user_set = 1;
        } else if (strcmp(argv[i], "-discovery-port") == 0) {
            if (i + 1 >= argc || parse_port(argv[++i], &config->discovery_port) < 0) {
                fprintf(stderr, "Invalid discovery port\n" USAGE);
                return -1;
            }
        } else {
            fprintf(stderr, "Unknown or incomplete argument: %s\n" USAGE, argv[i]);
            return -1;
        }
    }

    return 0;
}
