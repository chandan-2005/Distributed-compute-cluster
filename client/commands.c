#include <stdio.h>
#include <string.h>

#include "commands.h"
#include "common.h"
#include "protocol.h"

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
