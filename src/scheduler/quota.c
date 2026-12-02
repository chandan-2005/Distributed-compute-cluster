#include <string.h>
#include "common/common.h"
#include "conn.h"
#include "jobs.h"
#include "quota.h"


/* cores of every worker that is not DEAD */
static uint32_t cluster_cores(void)
{
    uint32_t t = 0;
    for (int i = 0; i < nworkers; i++)
        if (workers[i].state != WORKER_DEAD) t += workers[i].cores_total;
    return t;
}


/* cores held by this user's RUNNING jobs */
static uint32_t user_cores(const char *u)
{
    uint32_t t = 0;
    for (uint32_t i = 0; i + 1 < next_job_id; i++)
        if (jobs[i].state == JOB_RUNNING && !strcmp(jobs[i].owner, u))
            t += jobs[i].cores;
    return t;
}


/* strictly more than 50%; exactly 50% is not over quota */
static int over_quota(const char *u, uint32_t total)
{
    return total > 0 && 2ull * user_cores(u) > total;
}

int quota_should_skip(job_t *j, job_t **order, size_t n)
{
    uint32_t total = cluster_cores();
    if (!over_quota(j->owner, total)) return 0;

    for (size_t k = 0; k < n; k++) 
    {
        job_t *o = order[k];
        if (o->state != JOB_QUEUED) continue;              /* may have started this pass */
        if (!strcmp(o->owner, j->owner)) continue;         /* must be a different user */
        if (over_quota(o->owner, total)) continue;         /* ...who isn't over quota */
        if (j->quota_logged != o->id) 
        {                    /* log once per pair */
            j->quota_logged = o->id;
            log_line("[SCHEDULER]",
                     "Skipping Job %u (user %s, quota exceeded) in favor of Job %u (user %s)",
                     j->id, j->owner, o->id, o->owner);
        }

        return 1;

    }
    return 0;                                              /* nobody else waiting: no change */
}