#ifndef SCHEDULE_H
#define SCHEDULE_H

#include "common/protocol.h"
#include "state.h"

extern int sched_use_priority;                       /* 0 = FIFO, 1 = PRIORITY */

void schedule_pass(void);
void sched_job_done(int idx, const msg_hdr_t *h, const void *p);
void sched_heartbeat(int idx, const msg_hdr_t *h, const void *p);
void sched_check_workers(void);
void sched_worker_dead(worker_t *w, const char *why, int close_conn);
void sched_worker_lost(uint32_t worker_id);     /* connection closed */
void sched_cancel(int idx, const msg_hdr_t *h, const void *p);
void sched_drain(int idx);
void sched_need_binary(int idx, const msg_hdr_t *h, const void *p);
void sched_cache_report(int idx, const msg_hdr_t *h, const void *p);
void sched_checkpoint(int idx, const msg_hdr_t *h, const void *p);
void sched_migrate(int idx, const msg_hdr_t *h, const void *p);

#endif