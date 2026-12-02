#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include <poll.h>
#include <time.h>

#include "loop.h"
#include "commands.h"
#include "common/protocol.h"

#define PROMPT "client> "
#define LINE_MAX_LEN 1024
#define REPLY_TIMEOUT_MS 10000

static volatile sig_atomic_t got_sigint = 0;

// set while a command has been sent and its reply has not arrived yet
static int awaiting = 0;
// when the scheduler last sent something while a reply was pending
static long long last_activity_ms = 0;
// set once stdin reached EOF; the client leaves after the last reply
static int stdin_closed = 0;

typedef int (*command_fn)(Session *session, char *args);

static const struct {
    const char *name;
    command_fn run;
} commands[] = {
    { "nodes", cmd_nodes },
    { "submit", cmd_submit },
    { "status", cmd_status },
    { "logs", cmd_logs },
    { "cancel", cmd_cancel },
    { "migrate", cmd_migrate },
    { "crons", cmd_crons },
    { "cancel-cron", cmd_cancel_cron },
};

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

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

// Prints a line that arrived while the user may be typing, then brings
// the prompt back.
static void print_async(const char *text) {
    if (!logs_end_partial_line() && isatty(STDOUT_FILENO))
        printf("\r\033[K");
    printf("%s\n", text);
    if (!awaiting)
        print_prompt();
}

// Called after a reply has been printed: hands the prompt back.
static void finish_reply(void) {
    awaiting = 0;
    if (!stdin_closed)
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
    case MSG_NODES_REPLY:
        if (awaiting) {
            show_nodes_reply(payload, hdr->len);
            finish_reply();
        }
        break;
    case MSG_SUBMIT_REPLY:
        if (awaiting) {
            show_submit_reply(payload, hdr->len);
            finish_reply();
        }
        break;
    case MSG_STATUS_REPLY:
        if (awaiting) {
            show_status_reply(payload, hdr->len);
            finish_reply();
        }
        break;
    case MSG_LOG_DATA:
        show_log_data(payload, hdr->len);
        break;
    case MSG_LOG_END:
        if (show_log_end(payload, hdr->len))
            finish_reply();
        break;
    case MSG_CRONS_REPLY:
        if (awaiting) {
            show_crons_reply(payload, hdr->len);
            finish_reply();
        }
        break;
    case MSG_ERROR:
    case MSG_SIMPLE_REPLY:
        logs_abort();
        if (awaiting) {
            show_simple_reply(payload, hdr->len);
            finish_reply();
        }
        break;
    default:
        break;
    }
}

static void print_help(void) {
    printf("Commands:\n");
    printf("  help    show this list\n");
    printf("  nodes   list every worker and its free resources\n");
    printf("  submit  submit <binary> -cores <n> -ram <MB> -time <sec> -prio <1-3> [-gpu <n>]\n");
    printf("          [-depends-on <ids>] [-group <id>] [-preemptible] [-every <sec>]\n");
    printf("  status  show a job's state and worker: status <job_id>\n");
    printf("  logs    print a job's output: logs <job_id> [-f] (-f follows it live)\n");
    printf("  cancel  cancel a queued, waiting or running job: cancel <job_id>\n");
    printf("  migrate move a running job to another worker: migrate <job_id>\n");
    printf("  crons   list the recurring job templates\n");
    printf("  cancel-cron  stop a template from spawning jobs: cancel-cron <cron_id>\n");
    printf("  exit    leave the client (also quit, or Ctrl+D)\n");
}

// Returns 1 if the client should exit.
static int handle_line(Session *session, char *line) {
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
    if (strcmp(word, "help") == 0) {
        print_help();
        return 0;
    }

    char *args = strtok(NULL, "");
    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++) {
        if (strcmp(word, commands[i].name) == 0) {
            if (commands[i].run(session, args)) {
                awaiting = 1;
                last_activity_ms = now_ms();
            }
            return 0;
        }
    }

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
        last_activity_ms = now_ms();
        handle_message(&hdr, payload);
        free(payload);
    }
    return r;
}

// The scheduler forgets a client's pending request when the connection
// drops, so nothing from the old connection is waited for any more.
static void reset_connection_state(void) {
    awaiting = 0;
    logs_abort();
}

// Leaves the loop because the connection is gone. SIGINT goes back to its
// default, so Ctrl+C stops a reconnect that takes too long.
static int connection_lost(void) {
    printf("\n[Client] Connection to scheduler lost.\n");
    signal(SIGINT, SIG_DFL);
    return LOOP_LOST;
}

int loop_run(Session *session, ClientConfig *config) {
    (void)config;
    reset_connection_state();
    install_sigint_handler();
    if (!stdin_closed)
        print_prompt();

    for (;;) {
        if (stdin_closed && !awaiting) {
            printf("\n");
            return LOOP_QUIT;
        }

        // stdin is left alone while a reply is pending, so output stays in order
        int stdin_fd = (awaiting || stdin_closed) ? -1 : STDIN_FILENO;
        struct pollfd pfds[2] = {
            { stdin_fd, POLLIN, 0 },
            { session->fd, POLLIN, 0 },
        };

        // a reply that never comes is given up on, except while following logs
        int wait_ms = -1;
        if (awaiting && !logs_following()) {
            long long left = last_activity_ms + REPLY_TIMEOUT_MS - now_ms();
            wait_ms = left > 0 ? (int)left : 0;
        }

        int ready = poll(pfds, 2, wait_ms);
        if (ready == 0) {
            printf("[Client] No reply from the scheduler after %d seconds.\n",
                   REPLY_TIMEOUT_MS / 1000);
            awaiting = 0;
            logs_abort();
            if (!stdin_closed)
                print_prompt();
            continue;
        }
        if (ready < 0) {
            if (errno != EINTR)
                return connection_lost();
            if (got_sigint) {
                // Ctrl+C also gives up on a reply that is taking too long
                got_sigint = 0;
                awaiting = 0;
                logs_interrupt(session);
                printf("\n");
                print_prompt();
            }
            continue;
        }

        if (pfds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            if (session_fill(session) < 0 || drain_messages(session) < 0)
                return connection_lost();
        }

        if (pfds[0].revents & (POLLIN | POLLHUP)) {
            char line[LINE_MAX_LEN];
            if (fgets(line, sizeof line, stdin) == NULL) {
                stdin_closed = 1;
            } else {
                if (handle_line(session, line))
                    return LOOP_QUIT;
                if (!awaiting)
                    print_prompt();
            }
        }
    }
}
