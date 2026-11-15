#include <stdio.h>
#include <string.h>
#include "args.h"
#include "discovery.h"

int main(int argc, char *argv[]) {

    WorkerConfig config = {0};

    if (parse_arguments(argc, argv, &config) != 0) {
        return 1;
    }

    printf("Scheduler IP: %s\n", config.scheduler_ip);
    printf("Scheduler Port: %d\n", config.scheduler_port);
    printf("Cores: %d\n", config.cores);
    printf("RAM: %d MB\n", config.ram_mb);
    printf("GPU: %d\n", config.gpu);
    discovery(&config);

    return 0;
}