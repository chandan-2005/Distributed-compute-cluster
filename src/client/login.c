#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <poll.h>

#include "login.h"
#include "common/common.h"
#include "common/protocol.h"

#define LOGIN_TIMEOUT_MS 5000

// Reads one line from stdin without the trailing newline.
// Returns 0 on success, -1 on EOF or error.
static int read_line(char *buf, size_t size) {
    if (fgets(buf, (int)size, stdin) == NULL)
        return -1;

    buf[strcspn(buf, "\r\n")] = '\0';
    return 0;
}

static int prompt_username(char *out, size_t out_size) {
    char line[256];

    for (;;) {
        printf("Username: ");
        fflush(stdout);

        if (read_line(line, sizeof line) < 0) {
            printf("\n");
            return -1;
        }

        if (valid_username(line)) {
            safe_strcpy(out, out_size, line);
            return 0;
        }

        printf("Invalid username. Use 1 to 31 letters, digits, '_', '-' or '.'.\n");
    }
}

int login_send(int fd, const char *username) {
    login_req_t req;
    memset(&req, 0, sizeof req);
    safe_strcpy(req.username, sizeof req.username, username);

    if (send_msg(fd, MSG_LOGIN, &req, sizeof req) < 0)
        return -1;

    struct pollfd pfd = { fd, POLLIN, 0 };
    int ready;
    do {
        ready = poll(&pfd, 1, LOGIN_TIMEOUT_MS);
    } while (ready < 0 && errno == EINTR);

    if (ready <= 0)
        return -1;

    msg_hdr_t hdr;
    void *payload = NULL;
    if (recv_msg(fd, &hdr, &payload) < 0)
        return -1;
    free(payload);

    return hdr.type == MSG_LOGIN_OK ? 0 : -1;
}

int client_login(int fd, ClientConfig *config) {
    if (!config->user_set) {
        if (prompt_username(config->username, sizeof config->username) < 0)
            return -1;
        config->user_set = 1;
    }

    if (login_send(fd, config->username) < 0) {
        printf("[Client] Login failed: the scheduler did not accept the username.\n");
        return -1;
    }

    printf("Logged in as %s.\n", config->username);
    return 0;
}
