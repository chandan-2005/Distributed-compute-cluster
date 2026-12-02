#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "commands.h"
#include "common/common.h"
#include "common/protocol.h"

// the job the pending status request asked about, for the "not found" line
static uint32_t requested_id = 0;

int cmd_status(Session *session, char *args) {
    char *id_text = args ? strtok(args, " \t") : NULL;
    char *extra = id_text ? strtok(NULL, " \t") : NULL;

    id_req_t req;
    if (extra != NULL || parse_job_id(id_text, &req.id) < 0) {
        printf("Usage: status <job_id>\n");
        return 0;
    }

    if (session_send(session, MSG_STATUS, &req, sizeof req) < 0) {
        printf("[Client] Could not send the request to the scheduler.\n");
        return 0;
    }

    requested_id = req.id;
    return 1;
}

static int is_finished(uint32_t state) {
    return state == JOB_COMPLETED || state == JOB_FAILED ||
           state == JOB_CANCELLED || state == JOB_FAILED_PERMANENT;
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

    if (s.ndeps > 0 && s.ndeps <= MAX_DEPS) {
        printf("[Job %u] Depends on:", s.job_id);
        for (uint32_t i = 0; i < s.ndeps; i++)
            printf("%s Job %u", i ? "," : "", s.dep_ids[i]);
        printf("\n");
    }

    if (s.attempt > 1)
        printf("[Job %u] Attempt: %u of %d\n", s.job_id, s.attempt, MAX_JOB_ATTEMPTS);

    if (s.state == JOB_RUNNING) {
        printf("[Job %u] Current RAM: %uMB / %uMB limit\n",
               s.job_id, s.cur_ram_mb, s.ram_mb);
        printf("[Job %u] Page faults: %u\n", s.job_id, s.page_faults);
        printf("[Job %u] CPU time: %.1fs\n", s.job_id, s.cpu_time_ms / 1000.0);
    } else if (is_finished(s.state)) {
        printf("[Job %u] Peak RAM: %uMB\n", s.job_id, s.peak_ram_mb);
    }

    if (s.has_checkpoint) {
        char size[24];
        if (s.ckpt_size < 1024)
            snprintf(size, sizeof size, "%u bytes", s.ckpt_size);
        else
            snprintf(size, sizeof size, "%.1f KB", s.ckpt_size / 1024.0);
        printf("[Job %u] Checkpoint: #%u, %s, %us ago\n",
               s.job_id, s.ckpt_number, size, s.ckpt_age_sec);
    }

    if (s.reason[0] != '\0')
        printf("[Job %u] Reason: %s\n", s.job_id, s.reason);
}
