#include <stdio.h>
#include <signal.h>

#include "args.h"

int main(int argc, char *argv[]) {
    signal(SIGPIPE, SIG_IGN);

    ClientConfig config;
    if (parse_arguments(argc, argv, &config) < 0)
        return 1;

    return 0;
}
