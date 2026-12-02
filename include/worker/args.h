#ifndef ARGS_H
#define ARGS_H

typedef struct {
    char *scheduler_ip;
    int scheduler_port;

    int cores;
    int ram_mb;
    int gpu;

    int discovery_port;
    int discovery_port_set;
    
} WorkerConfig;

int parse_arguments(int argc, char *argv[],WorkerConfig *config);

#endif