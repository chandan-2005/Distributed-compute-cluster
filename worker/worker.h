#ifndef WORKER_H
#define WORKER_H

#include "job.h"

int  handle_scheduler_message(WorkerState *worker);
int  monitor_jobs(WorkerState *worker);
void send_heartbeat(WorkerState *worker);
void handle_admin_commands(WorkerState *worker);
int  worker_event_loop(WorkerState *worker);

#endif
