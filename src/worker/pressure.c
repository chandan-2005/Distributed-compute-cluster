#include <ctype.h>
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "pressure.h"

#define MEMORY_PRESSURE_PERCENT 90
#define MEMORY_PRESSURE_CHECKS 3
//limits this small are mostly the program's own startup size
#define MEMORY_MIN_LIMIT_MB 16

#ifdef __linux__

static uint64_t mapped_mb(pid_t pid)
{
    char path[64];
    unsigned long pages;

    snprintf(path, sizeof(path), "/proc/%d/statm", (int)pid);
    FILE *f = fopen(path, "r");

    if (f == NULL)
        return 0;

    if (fscanf(f, "%lu", &pages) != 1)
        pages = 0;

    fclose(f);

    long page_size = sysconf(_SC_PAGESIZE);

    if (page_size <= 0)
        page_size = 4096;

    return (uint64_t)pages * (uint64_t)page_size / (1024 * 1024);
}

int job_memory_exhausted(Job *job)
{
    uint64_t limit = job->ram_mb;

    if (limit < MEMORY_MIN_LIMIT_MB || job->pid <= 0)
        return 0;

    //cur_ram_mb is the resident size, refreshed by update_job_telemetry()
    if (mapped_mb(job->pid) * 100 >= limit * MEMORY_PRESSURE_PERCENT &&
        (uint64_t)job->cur_ram_mb * 100 >= limit * MEMORY_PRESSURE_PERCENT)
        job->memory_checks++;
    else
        job->memory_checks = 0;

    return job->memory_checks >= MEMORY_PRESSURE_CHECKS;
}

int job_group_size(pid_t pgid)
{
    DIR *dir = opendir("/proc");

    if (dir == NULL)
        return 0;

    int count = 0;
    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL) {
        if (!isdigit((unsigned char)entry->d_name[0]))
            continue;

        char path[320], line[512];

        snprintf(path, sizeof(path), "/proc/%s/stat", entry->d_name);
        FILE *f = fopen(path, "r");

        if (f == NULL)
            continue;

        char *got = fgets(line, sizeof(line), f);

        fclose(f);

        if (got == NULL)
            continue;

        //after the command name: state ppid pgrp
        char *after_name = strrchr(line, ')');
        char state;
        int ppid, pgrp;

        if (after_name != NULL &&
            sscanf(after_name + 1, " %c %d %d", &state, &ppid, &pgrp) == 3 &&
            pgrp == (int)pgid && state != 'Z')
            count++;
    }

    closedir(dir);
    return count;
}

#else

int job_memory_exhausted(Job *job)
{
    (void)job;
    return 0;   //macOS compares the resident size with ram directly
}

int job_group_size(pid_t pgid)
{
    (void)pgid;
    return 0;
}

#endif
