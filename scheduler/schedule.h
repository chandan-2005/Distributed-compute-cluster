#ifndef SCHEDULE_H
#define SCHEDULE_H

#include "protocol.h"

extern int sched_use_priority;                       /* 0 = FIFO, 1 = PRIORITY */

void schedule_pass(void);
void sched_job_done(int idx, const msg_hdr_t *h, const void *p);
void sched_heartbeat(int idx, const msg_hdr_t *h, const void *p);

#endif