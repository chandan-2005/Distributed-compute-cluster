#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include <poll.h>

#include "loop.h"
#include "protocol.h"

#define PROMPT "client> "
#define LINE_MAX_LEN 1024

static volatile sig_atomic_t got_sigint = 0;

static void on_sigint(int sig) {
    (void)sig;
    got_sigint = 1;
}

// no SA_RESTART, so poll() returns EINTR and the loop notices Ctrl+C
static void install_sigint_handler(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
}

static void print_prompt(void) {
    printf(PROMPT);
    fflush(stdout);
}

// Prints a line that arrived while the user may be typing, then brings
// the prompt back.
static void print_async(const char *text) {
    if (isatty(STDOUT_FILENO))
        printf("\r\033[K");
    printf("%s\n", text);
    print_prompt();
}

static void handle_event(const void *payload, uint32_t len) {
    if (len != sizeof(event_t))
        return;

    event_t ev;
    memcpy(&ev, payload, sizeof ev);
    ev.text[sizeof ev.text - 1] = '\0';
    print_async(ev.text);
}

static void handle_message(const msg_hdr_t *hdr, const void *payload) {
    switch (hdr->type) {
    case MSG_EVENT:
        handle_event(payload, hdr->len);
        break;
    default:
        break;
    }
}

static void print_help(void) {
    printf("Commands:\n");
    printf("  help    show this list\n");
    printf("  exit    leave the client (also quit, or Ctrl+D)\n");
}

// Returns 1 if the client should exit.
static int handle_line(char *line) {
    while (isspace((unsigned char)*line))
        line++;
    size_t n = strlen(line);
    while (n > 0 && isspace((unsigned char)line[n - 1]))
        line[--n] = '\0';

    if (n == 0)
        return 0;

    char *word = strtok(line, " \t");
    if (strcmp(word, "exit") == 0 || strcmp(word, "quit") == 0)
        return 1;
    if (strcmp(word, "help") == 0)
        print_help();
    else
        printf("Unknown command '%s'. Type 'help' for the list.\n", word);
    return 0;
}

// Drains every complete message the session has buffered.
// Returns 0 on success, -1 if the stream is corrupt.
static int drain_messages(Session *session) {
    msg_hdr_t hdr;
    void *payload;
    int r;

    while ((r = session_next(session, &hdr, &payload)) == 1) {
        handle_message(&hdr, payload);
        free(payload);
    }
    return r;
}

int loop_run(Session *session, ClientConfig *config) {
    (void)config;
    install_sigint_handler();
    print_prompt();

    for (;;) {
        struct pollfd pfds[2] = {
            { STDIN_FILENO, POLLIN, 0 },
            { session->fd, POLLIN, 0 },
        };

        int ready = poll(pfds, 2, -1);
        if (ready < 0) {
            if (errno != EINTR)
                return 1;
            if (got_sigint) {
                got_sigint = 0;
                printf("\n");
                print_prompt();
            }
            continue;
        }

        if (pfds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            if (session_fill(session) < 0 || drain_messages(session) < 0) {
                printf("\n[Client] Connection to scheduler lost.\n");
                return 1;
            }
        }

        if (pfds[0].revents & (POLLIN | POLLHUP)) {
            char line[LINE_MAX_LEN];
            if (fgets(line, sizeof line, stdin) == NULL) {
                printf("\n");
                return 0;
            }
            if (handle_line(line))
                return 0;
            print_prompt();
        }
    }
}
