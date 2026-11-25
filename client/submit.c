#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>

#include "commands.h"
#include "common.h"
#include "protocol.h"

#define USAGE \
    "Usage: submit <binary> -cores <n> -ram <MB> -time <sec> -prio <1-3> [-gpu <n>]\n"

// Parses a whole decimal number in [min, max]. Returns 0 on success.
static int parse_uint(const char *text, unsigned long min, unsigned long max, uint32_t *out) {
    char *end;
    errno = 0;
    unsigned long v = strtoul(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || text[0] == '-')
        return -1;
    if (v < min || v > max)
        return -1;
    *out = (uint32_t)v;
    return 0;
}

// Reads the value after a flag into *out, printing a message on failure.
static int flag_value(const char *flag, char *value, unsigned long min,
                      unsigned long max, uint32_t *out) {
    if (value == NULL) {
        printf("[Client] Missing value for %s.\n", flag);
        return -1;
    }
    if (parse_uint(value, min, max, out) < 0) {
        if (max == UINT32_MAX)
            printf("[Client] Invalid value '%s' for %s (expected a whole number, at least %lu).\n",
                   value, flag, min);
        else
            printf("[Client] Invalid value '%s' for %s (expected %lu to %lu).\n",
                   value, flag, min, max);
        return -1;
    }
    return 0;
}

// A relative path is made absolute, so the scheduler (which reads the file)
// finds it even when it runs from another directory. Bare command names
// and paths that cannot be resolved are sent as they are.
static void fill_path(char *dst, size_t size, const char *binary) {
    char resolved[PATH_MAX];
    if (strchr(binary, '/') != NULL && realpath(binary, resolved) != NULL &&
        strlen(resolved) < size) {
        safe_strcpy(dst, size, resolved);
        return;
    }
    safe_strcpy(dst, size, binary);
}

int cmd_submit(Session *session, char *args) {
    char *binary = args ? strtok(args, " \t") : NULL;
    if (binary == NULL) {
        printf(USAGE);
        return 0;
    }
    if (strlen(binary) >= MAX_PATH_LEN) {
        printf("[Client] The binary path is too long.\n");
        return 0;
    }

    submit_req_t req;
    memset(&req, 0, sizeof req);
    int have_cores = 0, have_ram = 0, have_time = 0, have_prio = 0;

    char *flag;
    while ((flag = strtok(NULL, " \t")) != NULL) {
        char *value = strtok(NULL, " \t");
        int bad;

        if (strcmp(flag, "-cores") == 0) {
            bad = flag_value(flag, value, 1, UINT32_MAX, &req.cores);
            have_cores = 1;
        } else if (strcmp(flag, "-ram") == 0) {
            bad = flag_value(flag, value, 1, UINT32_MAX, &req.ram_mb);
            have_ram = 1;
        } else if (strcmp(flag, "-time") == 0) {
            bad = flag_value(flag, value, 1, UINT32_MAX, &req.time_sec);
            have_time = 1;
        } else if (strcmp(flag, "-prio") == 0) {
            bad = flag_value(flag, value, 1, 3, &req.prio);
            have_prio = 1;
        } else if (strcmp(flag, "-gpu") == 0) {
            bad = flag_value(flag, value, 0, UINT32_MAX, &req.gpu);
        } else {
            printf("[Client] Unknown flag '%s'.\n" USAGE, flag);
            return 0;
        }
        if (bad)
            return 0;
    }

    if (!have_cores || !have_ram || !have_time || !have_prio) {
        printf("[Client] Missing required flag(s):%s%s%s%s\n" USAGE,
               have_cores ? "" : " -cores", have_ram ? "" : " -ram",
               have_time ? "" : " -time", have_prio ? "" : " -prio");
        return 0;
    }

    fill_path(req.path, sizeof req.path, binary);
    if (session_send(session, MSG_SUBMIT, &req, sizeof req) < 0) {
        printf("[Client] Could not send the request to the scheduler.\n");
        return 0;
    }
    return 1;
}

void show_submit_reply(const void *payload, uint32_t len) {
    if (len != sizeof(submit_reply_t)) {
        printf("[Client] Malformed reply from the scheduler.\n");
        return;
    }

    submit_reply_t r;
    memcpy(&r, payload, sizeof r);
    r.msg[sizeof r.msg - 1] = '\0';

    switch (r.ok) {
    case SUBMIT_OK:
        printf("[Client] Job submitted.\n");
        printf("[Client] Job ID assigned: %u\n", r.job_id);
        break;
    case SUBMIT_QUEUE_FULL:
        printf("[Client] The job queue is full (QUEUE_FULL). Try again later.\n");
        break;
    default:
        printf("[Client] Submit rejected: %s\n", r.msg);
        break;
    }
}
