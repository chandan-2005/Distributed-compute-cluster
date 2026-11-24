#include <stdio.h>
#include <signal.h>
#include <unistd.h>

#include "args.h"
#include "connect.h"

int main(int argc, char *argv[]) {
    signal(SIGPIPE, SIG_IGN);

    ClientConfig config;
    if (parse_arguments(argc, argv, &config) < 0)
        return 1;

    int fd = connect_scheduler(&config);
    if (fd < 0)
        return 1;

    close(fd);
    return 0;
}
