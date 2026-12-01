#include <stdio.h>

#include "checkpoint.h"

void checkpoint_path(const Job *job, char *out, size_t size)
{
    snprintf(out, size, "%s/%s", job->job_dir, CHECKPOINT_DIR);
}
