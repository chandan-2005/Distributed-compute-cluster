#ifndef CACHE_H
#define CACHE_H

#include <stddef.h>

#include "job.h"

/*
 * Executable cache (Section 13).  Programs are stored in a folder named
 * by OSN_CACHE_DIR (default "cache", relative to the working directory),
 * one file per program called <file name>.<sha1>.
 */

//creates the cache folder and reads OSN_CACHE_DIR
int cache_init(void);

//writes a received program into the cache, 0 on success
int cache_store(const char *name, const char *sha,
                const void *data, size_t size);

//looks for a program by hash, fills in its path and returns 0 if found
int cache_find(const char *sha, char *path, size_t size);

//copies a cached program to dest (the job's own directory)
int cache_copy(const char *src, const char *dest);

//fills out with the hash of every cached program, returns how many
int cache_list(char (*out)[SHA_FIELD_LEN], int max);

//tells the scheduler which programs this worker has
int cache_send_report(WorkerState *worker);

#endif
