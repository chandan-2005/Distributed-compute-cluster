#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include "commands.h"
#include "common/common.h"
#include "common/protocol.h"

int parse_job_id(const char *text, uint32_t *id) {
    if (text == NULL || text[0] == '-')
        return -1;

    char *end;
    errno = 0;
    unsigned long v = strtoul(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || v == 0 || v > UINT32_MAX)
        return -1;

    *id = (uint32_t)v;
    return 0;
}

int cmd_cancel(Session *session, char *args) {
    char *id_text = args ? strtok(args, " \t") : NULL;
    char *extra = id_text ? strtok(NULL, " \t") : NULL;

    id_req_t req;
    if (extra != NULL || parse_job_id(id_text, &req.id) < 0) {
        printf("Usage: cancel <job_id>\n");
        return 0;
    }

    if (session_send(session, MSG_CANCEL, &req, sizeof req) < 0) {
        printf("[Client] Could not send the request to the scheduler.\n");
        return 0;
    }
    return 1;
}

int cmd_migrate(Session *session, char *args) {
    char *id_text = args ? strtok(args, " \t") : NULL;
    char *extra = id_text ? strtok(NULL, " \t") : NULL;

    id_req_t req;
    if (extra != NULL || parse_job_id(id_text, &req.id) < 0) {
        printf("Usage: migrate <job_id>\n");
        return 0;
    }

    if (session_send(session, MSG_MIGRATE, &req, sizeof req) < 0) {
        printf("[Client] Could not send the request to the scheduler.\n");
        return 0;
    }
    return 1;
}

int cmd_nodes(Session *session, char *args) {
    (void)args;
    if (session_send(session, MSG_NODES, NULL, 0) < 0) {
        printf("[Client] Could not send the request to the scheduler.\n");
        return 0;
    }
    return 1;
}

void show_nodes_reply(const void *payload, uint32_t len) {
    nodes_reply_t head;
    if (len < sizeof head) {
        printf("[Client] Malformed reply from the scheduler.\n");
        return;
    }
    memcpy(&head, payload, sizeof head);

    if ((uint64_t)len != sizeof head + (uint64_t)head.count * sizeof(node_info_t)) {
        printf("[Client] Malformed reply from the scheduler.\n");
        return;
    }

    printf("--- Cluster Status ---\n");
    printf("%-6s %-10s %-18s %-16s %-16s %s\n",
           "ID", "Status", "Cores (Free/Total)", "RAM (Free/Total)",
           "GPU (Free/Total)", "Jobs");

    const char *rows = (const char *)payload + sizeof head;
    for (uint32_t i = 0; i < head.count; i++) {
        node_info_t n;
        memcpy(&n, rows + i * sizeof n, sizeof n);
        char cores[32], ram[32], gpu[32];
        snprintf(cores, sizeof cores, "%u / %u", n.cores_free, n.cores_total);
        snprintf(ram, sizeof ram, "%u / %u", n.ram_free_mb, n.ram_total_mb);
        snprintf(gpu, sizeof gpu, "%u / %u", n.gpu_free, n.gpu_total);
        printf("%-6u %-10s %-18s %-16s %-16s %u\n",
               n.worker_id, worker_state_str((worker_state_t)n.state),
               cores, ram, gpu, n.running_jobs);
    }

    if (head.count == 0)
        printf("(no workers connected)\n");
    printf("----------------------\n");
}

void show_simple_reply(const void *payload, uint32_t len) {
    if (len != sizeof(simple_reply_t)) {
        printf("[Client] Malformed reply from the scheduler.\n");
        return;
    }

    simple_reply_t r;
    memcpy(&r, payload, sizeof r);
    r.msg[sizeof r.msg - 1] = '\0';
    printf("%s\n", r.msg);
}
