#ifndef DISCOVERY_H
#define DISCOVERY_H

#include "args.h"
#include "job.h"

/*
 * Finds the scheduler (UDP discovery first, command-line fallback second),
 * connects over TCP and registers this worker.  On success the scheduler's
 * worker ID is stored in worker->worker_id and the connected socket is
 * returned (and stored in worker->scheduler_fd).  Returns -1 on failure.
 */
int discovery(WorkerConfig *config, WorkerState *worker);

#endif