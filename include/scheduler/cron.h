#ifndef SCHED_CRON_H
#define SCHED_CRON_H
#include "common/protocol.h"

/* registers a template, returns its id (>0) or 0 if the table is full */
uint32_t cron_register(int conn_idx, const char *owner, const submit_req_t *r);

void cron_tick(void);                        /* call about once a second */

void cron_list(int idx);                     /* MSG_CRONS */

void cron_cancel(int idx, const msg_hdr_t *h, const void *p);   /* MSG_CANCEL_CRON */

void cron_conn_closed(int idx);              /* owner disconnected */

#endif