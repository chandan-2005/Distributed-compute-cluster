#ifndef SCHED_QUOTA_H
#define SCHED_QUOTA_H
#include <stddef.h>
#include "state.h"

/* 1 if j must be skipped this pass: its user holds more than 50% of the
   cluster's cores and another user (not over quota) has a QUEUED job. */

int quota_should_skip(job_t *j, job_t **order, size_t n);


#endif