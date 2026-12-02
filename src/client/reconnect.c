#include <stdio.h>
#include <unistd.h>

#include "reconnect.h"
#include "connect.h"
#include "login.h"

#define RECONNECT_ATTEMPTS 5
#define RECONNECT_DELAY_SEC 2

int reconnect_scheduler(const ClientConfig *config) {
    for (int attempt = 1; attempt <= RECONNECT_ATTEMPTS; attempt++) {
        printf("[Client] Reconnecting (attempt %d/%d)...\n", attempt, RECONNECT_ATTEMPTS);

        int fd = connect_scheduler(config);
        if (fd >= 0) {
            if (login_send(fd, config->username) == 0) {
                printf("[Client] Reconnected as %s.\n", config->username);
                return fd;
            }
            close(fd);
        }

        if (attempt < RECONNECT_ATTEMPTS)
            sleep(RECONNECT_DELAY_SEC);
    }

    printf("[Client] Could not reach the scheduler. Giving up.\n");
    return -1;
}
