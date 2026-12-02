#ifndef SCHED_JOBS_H
#define SCHED_JOBS_H

#include "state.h"

extern job_t    jobs[MAX_JOBS];
extern uint32_t next_job_id;          /* next id to hand out, starts at 1 */

job_t *job_find(uint32_t id);                         /* NULL if unknown */
int    queue_len(void);                               /* number of QUEUED jobs */
void   job_set_state(job_t *j, job_state_t ns, const char *detail);
void   job_event(const job_t *j, const char *fmt, ...); /* push [Event] to owner */

#endif