/* deps.h */
#ifndef SCHED_DEPS_H
#define SCHED_DEPS_H
#include "state.h"
#include "protocol.h"

/* Resolve deps and groups from a submit. 0 = ok, -1 = bad (err filled in). */
int  deps_resolve(
    const submit_req_t *r,
     uint32_t *ids, 
     uint32_t *n,              
     char *err, size_t errlen);

     
void deps_on_job_final(job_t *j);       /* call whenever a job reaches a final state */

#endif