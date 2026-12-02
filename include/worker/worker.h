#ifndef WORKER_H
#define WORKER_H

#include "job.h"

int  handle_scheduler_message(WorkerState *worker);
int  monitor_jobs(WorkerState *worker);
void send_heartbeat(WorkerState *worker);          /* sends one now      */
void maybe_send_heartbeat(WorkerState *worker);    /* every 2 s, if due  */
int  heartbeat_wait_ms(const WorkerState *worker, int max_ms);
void handle_admin_commands(WorkerState *worker);
int  worker_event_loop(WorkerState *worker);

#endif