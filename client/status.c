#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include "commands.h"
#include "common.h"
#include "protocol.h"

// the job the pending status request asked about, for the "not found" line
static uint32_t requested_id = 0;

int cmd_status(Session *session, char *args) {
    char *id_text = args ? strtok(args, " \t") : NULL;
    char *extra = id_text ? strtok(NULL, " \t") : NULL;

    char *end = NULL;
    unsigned long id = 0;
    if (id_text != NULL) {
        errno = 0;
        id = strtoul(id_text, &end, 10);
    }

    if (id_text == NULL || extra != NULL || *end != '\0' || errno != 0 ||
        id_text[0] == '-' || id == 0 || id > UINT32_MAX) {
        printf("Usage: status <job_id>\n");
        return 0;
    }

    id_req_t req = { (uint32_t)id };
    if (session_send(session, MSG_STATUS, &req, sizeof req) < 0) {
        printf("[Client] Could not send the request to the scheduler.\n");
        return 0;
    }

    requested_id = req.id;
    return 1;
}

void show_status_reply(const void *payload, uint32_t len) {
    if (len != sizeof(status_reply_t)) {
        printf("[Client] Malformed reply from the scheduler.\n");
        return;
    }

    status_reply_t s;
    memcpy(&s, payload, sizeof s);
    s.owner[sizeof s.owner - 1] = '\0';
    s.reason[sizeof s.reason - 1] = '\0';

    if (!s.found) {
        printf("[Client] Job %u not found.\n", requested_id);
        return;
    }

    printf("[Job %u] Status: %s\n", s.job_id, job_state_str((job_state_t)s.state));
    printf("[Job %u] User: %s\n", s.job_id, s.owner);
    printf("[Job %u] Resources: %u cores, %u MB RAM, %u GPU, priority %u\n",
           s.job_id, s.cores, s.ram_mb, s.gpu, s.prio);

    if (s.worker_id != 0)
        printf("[Job %u] Assigned to: Worker %u\n", s.job_id, s.worker_id);
    else
        printf("[Job %u] Assigned to: None\n", s.job_id);

    if (s.reason[0] != '\0')
        printf("[Job %u] Reason: %s\n", s.job_id, s.reason);
}
