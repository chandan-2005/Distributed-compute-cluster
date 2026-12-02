#include <stdio.h>
#include <string.h>

#include "commands.h"
#include "common/protocol.h"

int cmd_crons(Session *session, char *args) {
    (void)args;
    if (session_send(session, MSG_CRONS, NULL, 0) < 0) {
        printf("[Client] Could not send the request to the scheduler.\n");
        return 0;
    }
    return 1;
}

int cmd_cancel_cron(Session *session, char *args) {
    char *id_text = args ? strtok(args, " \t") : NULL;
    char *extra = id_text ? strtok(NULL, " \t") : NULL;

    id_req_t req;
    if (extra != NULL || parse_job_id(id_text, &req.id) < 0) {
        printf("Usage: cancel-cron <cron_id>\n");
        return 0;
    }

    if (session_send(session, MSG_CANCEL_CRON, &req, sizeof req) < 0) {
        printf("[Client] Could not send the request to the scheduler.\n");
        return 0;
    }
    return 1;
}

void show_crons_reply(const void *payload, uint32_t len) {
    crons_reply_t head;
    if (len < sizeof head) {
        printf("[Client] Malformed reply from the scheduler.\n");
        return;
    }
    memcpy(&head, payload, sizeof head);

    if ((uint64_t)len != sizeof head + (uint64_t)head.count * sizeof(cron_info_t)) {
        printf("[Client] Malformed reply from the scheduler.\n");
        return;
    }

    if (head.count == 0) {
        printf("No cron templates.\n");
        return;
    }

    printf("--- Cron Templates ---\n");
    printf("%-6s %-9s %-6s %-16s %s\n", "ID", "Every", "Runs", "User", "Command");

    const char *rows = (const char *)payload + sizeof head;
    for (uint32_t i = 0; i < head.count; i++) {
        cron_info_t c;
        memcpy(&c, rows + i * sizeof c, sizeof c);
        c.owner[sizeof c.owner - 1] = '\0';
        c.path[sizeof c.path - 1] = '\0';

        char every[16];
        snprintf(every, sizeof every, "%us", c.every_sec);
        printf("%-6u %-9s %-6u %-16s %s\n", c.cron_id, every, c.runs, c.owner, c.path);
    }
    printf("----------------------\n");
}
