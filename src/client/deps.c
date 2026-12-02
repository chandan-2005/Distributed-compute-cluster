#include <stdio.h>
#include <string.h>

#include "deps.h"
#include "commands.h"

static int bad_list(const char *list) {
    printf("[Client] Invalid -depends-on value '%s' (use job ids and g<group id>, like 1,2,g3).\n",
           list);
    return -1;
}

int parse_depends(const char *list, submit_req_t *req) {
    const char *p = list;
    req->ndeps = 0;
    req->ndep_groups = 0;

    while (*p != '\0') {
        const char *comma = strchr(p, ',');
        size_t n = comma ? (size_t)(comma - p) : strlen(p);
        char item[24];

        if (n == 0 || n >= sizeof item)
            return bad_list(list);
        memcpy(item, p, n);
        item[n] = '\0';

        int is_group = item[0] == 'g';
        uint32_t id;
        if (parse_job_id(item + is_group, &id) < 0)
            return bad_list(list);

        if (is_group && req->ndep_groups < MAX_DEPS) {
            req->dep_groups[req->ndep_groups++] = id;
        } else if (!is_group && req->ndeps < MAX_DEPS) {
            req->dep_ids[req->ndeps++] = id;
        } else {
            printf("[Client] Too many dependencies (at most %d jobs and %d groups).\n",
                   MAX_DEPS, MAX_DEPS);
            return -1;
        }

        if (comma == NULL)
            break;
        p = comma + 1;
        if (*p == '\0')
            return bad_list(list);
    }

    return 0;
}

void describe_depends(const submit_req_t *req, char *out, size_t size) {
    size_t used = 0;
    out[0] = '\0';

    for (uint32_t i = 0; i < req->ndeps && used < size; i++)
        used += snprintf(out + used, size - used, "%sJob %u", used ? ", " : "", req->dep_ids[i]);
    for (uint32_t i = 0; i < req->ndep_groups && used < size; i++)
        used += snprintf(out + used, size - used, "%sGroup %u", used ? ", " : "", req->dep_groups[i]);
}
