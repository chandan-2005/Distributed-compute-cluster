#ifndef SCHED_LOGS_H
#define SCHED_LOGS_H
#include "common/protocol.h"
#include "state.h"

void logs_on_output(int idx, const msg_hdr_t *h, const void *p);   /* MSG_W_OUTPUT */
void logs_on_request(int idx, const msg_hdr_t *h, const void *p);  /* MSG_LOGS */
void logs_job_finished(job_t *j);                                  /* footer to followers */

#endif