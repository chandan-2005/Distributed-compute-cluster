#ifndef CHECKPOINT_H
#define CHECKPOINT_H

#include <stddef.h>

#include "job.h"

/*
 * Checkpoints (Section 14).  A job saves its progress by writing
 * $OSN_CHECKPOINT_DIR/state; the worker notices and sends it on.
 */

#define CHECKPOINT_DIR "checkpoint"
#define CHECKPOINT_STATE "state"

//absolute path of the job's checkpoint directory
void checkpoint_path(const Job *job, char *out, size_t size);

//puts a checkpoint the scheduler sent into the job's checkpoint directory
//(which must exist), so the job can carry on from it. 0 on success
int checkpoint_restore(Job *job);

//sends the job's checkpoint to the scheduler if it changed since last
//time. returns -1 only if the scheduler connection failed
int check_checkpoint(WorkerState *worker, Job *job);

#endif
