
#ifndef SCHED_PREEMPT_H
#define SCHED_PREEMPT_H
#include "state.h"

/* Kill just enough preemptible jobs on one worker to fit j.
   Returns that worker (resources already freed in the books), or NULL. */
worker_t *preempt_for(job_t *j);

/* 1 while j is a preempted job still waiting for its P1 job to start */

int preempt_hold_active(job_t *j);


#endif