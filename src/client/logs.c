#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "commands.h"
#include "common/common.h"
#include "common/protocol.h"

// the job whose output is being printed, 0 when no logs request is open
static uint32_t logs_job = 0;
// 1 for logs -f: the request stays open until the job finishes
static int following = 0;
// whether anything was printed, and whether it ended with a newline
static int printed_any = 0;
static int at_line_start = 1;

int cmd_logs(Session *session, char *args) {
    char *id_text = args ? strtok(args, " \t") : NULL;
    char *extra = id_text ? strtok(NULL, " \t") : NULL;
    int follow = 0;

    if (extra != NULL && strcmp(extra, "-f") == 0) {
        follow = 1;
        extra = strtok(NULL, " \t");
    }

    logs_req_t req;
    memset(&req, 0, sizeof req);
    if (extra != NULL || parse_job_id(id_text, &req.job_id) < 0) {
        printf("Usage: logs <job_id> [-f]\n");
        return 0;
    }
    req.follow = (uint32_t)follow;

    if (session_send(session, MSG_LOGS, &req, sizeof req) < 0) {
        printf("[Client] Could not send the request to the scheduler.\n");
        return 0;
    }

    logs_job = req.job_id;
    following = follow;
    printed_any = 0;
    at_line_start = 1;
    return 1;
}

void show_log_data(const void *payload, uint32_t len) {
    output_chunk_t chunk;
    if (len < sizeof chunk)
        return;
    memcpy(&chunk, payload, sizeof chunk);

    // data for a request that was abandoned (Ctrl+C) is dropped
    if (logs_job == 0 || chunk.job_id != logs_job)
        return;
    if ((uint64_t)len != sizeof chunk + (uint64_t)chunk.len || chunk.len == 0)
        return;

    const char *text = (const char *)payload + sizeof chunk;
    fwrite(text, 1, chunk.len, stdout);
    fflush(stdout);
    printed_any = 1;
    at_line_start = text[chunk.len - 1] == '\n';
}

int show_log_end(const void *payload, uint32_t len) {
    (void)payload;
    (void)len;
    if (logs_job == 0)
        return 0;

    if (following) {
        if (printed_any && !at_line_start)
            printf("\n");
        printf("-- Job %u finished --\n", logs_job);
    } else if (!printed_any) {
        printf("[Client] Job %u has no output yet.\n", logs_job);
    } else if (!at_line_start) {
        printf("\n");
    }
    logs_job = 0;
    following = 0;
    return 1;
}

int logs_end_partial_line(void) {
    if (logs_job == 0 || at_line_start)
        return 0;
    printf("\n");
    at_line_start = 1;
    return 1;
}

int logs_following(void) {
    return following;
}

void logs_abort(void) {
    logs_job = 0;
    following = 0;
}

void logs_interrupt(Session *session) {
    if (following) {
        // job_id 0 tells the scheduler to stop streaming to this client
        logs_req_t stop;
        memset(&stop, 0, sizeof stop);
        session_send(session, MSG_LOGS, &stop, sizeof stop);
    }
    logs_abort();
}
