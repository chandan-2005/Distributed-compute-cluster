#include <stdio.h>
#include <signal.h>
#include <unistd.h>

#include "args.h"
#include "connect.h"
#include "login.h"
#include "loop.h"
#include "reconnect.h"
#include "session.h"

int main(int argc, char *argv[]) {
    signal(SIGPIPE, SIG_IGN);

    // stdio must not read ahead of poll(), or piped lines would be missed
    setvbuf(stdin, NULL, _IONBF, 0);

    ClientConfig config;
    if (parse_arguments(argc, argv, &config) < 0)
        return 1;

    int fd = connect_scheduler(&config);
    if (fd < 0)
        return 1;

    if (client_login(fd, &config) < 0) {
        close(fd);
        return 1;
    }

    Session session;
    session_init(&session, fd);

    int status;
    while ((status = loop_run(&session, &config)) == LOOP_LOST) {
        session_close(&session);

        fd = reconnect_scheduler(&config);
        if (fd < 0)
            return 1;
        session_init(&session, fd);
    }

    session_close(&session);
    return status;
}
