
#include "args.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>

int parse_arguments(int argc, char *argv[], WorkerConfig *config)
{
    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--scheduler-ip") == 0 && i + 1 < argc)
        {
            config->scheduler_ip = argv[++i];
        }

        else if (strcmp(argv[i], "--scheduler-port") == 0 && i + 1 < argc)
        {
            config->scheduler_port = atoi(argv[++i]);
        }

        else if (strcmp(argv[i], "--cores") == 0 && i + 1 < argc)
        {
            config->cores = atoi(argv[++i]);
        }

        else if (strcmp(argv[i], "--ram") == 0 && i + 1 < argc)
        {
            config->ram_mb = atoi(argv[++i]);
        }

        else if (strcmp(argv[i], "--gpu") == 0 && i + 1 < argc)
        {
            config->gpu = atoi(argv[++i]);
        }

        else if (strcmp(argv[i], "--discovery-port") == 0 && i + 1 < argc)
        {
            config->discovery_port = atoi(argv[++i]);
            config->discovery_port_set = 1;
        }

        else
        {
            fprintf(stderr, "Unknown or incomplete argument: %s\n", argv[i]);
            return -1;
        }
    }

    return 0;
}
