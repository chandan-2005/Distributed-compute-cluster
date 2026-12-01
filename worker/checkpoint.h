#ifndef CHECKPOINT_H
#define CHECKPOINT_H

#include <stddef.h>

#include "job.h"

/*
 * Checkpoints (Section 14).  Every job gets a directory of its own,
 * given to it in OSN_CHECKPOINT_DIR, where it can save its progress.
 */

#define CHECKPOINT_DIR "checkpoint"
#define CHECKPOINT_STATE "state"

//absolute path of the job's checkpoint directory
void checkpoint_path(const Job *job, char *out, size_t size);

#endif
