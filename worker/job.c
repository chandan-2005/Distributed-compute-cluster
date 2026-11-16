#include <sys/types.h>
#include <sys/socket.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <arpa/inet.h>

#include "job.h"

#define HEADER_LEN 10
#define MAX_BODY_LEN 1024

#define JOB_BODY_LEN (sizeof(uint32_t) + MAX_PATH_LEN + \
                      (9 * sizeof(uint32_t)) + \
                      (2 * MAX_DEPS * sizeof(uint32_t)) + \
                      sizeof(uint32_t))

static int recv_all(int fd, void *buffer, size_t length)
{
    size_t received = 0;
    char *ptr = buffer;

    while (received < length)
    {
        ssize_t n = recv(fd, ptr + received,
                         length - received, 0);

        if (n < 0)
        {
            if (errno == EINTR)
                continue;

            perror("recv");
            return -1;
        }

        if (n == 0)
            return 0;

        received += (size_t)n;
    }

    return 1;
}

static uint32_t read_u32(const unsigned char **ptr)
{
    uint32_t value;

    memcpy(&value, *ptr, sizeof(value));
    *ptr += sizeof(value);

    return ntohl(value);
}

static void add_job(WorkerState *worker, Job *job)
{
    job->next = worker->jobs;
    worker->jobs = job;
    worker->job_count++;
}

void create_job_listener(int tcp_fd, WorkerState *worker)
{
    char header[HEADER_LEN + 1];
    unsigned char body[MAX_BODY_LEN];

    // 1. Receive complete header
    int result = recv_all(tcp_fd, header, HEADER_LEN);

    if (result <= 0)
    {
        fprintf(stderr, "Failed to receive header\n");
        return;
    }

    header[HEADER_LEN] = '\0';

    // 2. Validate message type and header
    if (header[0] != 'J' || header[1] != '|')
    {
        fprintf(stderr, "Invalid message header\n");
        return;
    }

    for (int i = 2; i < HEADER_LEN; i++)
    {
        if (header[i] < '0' || header[i] > '9')
        {
            fprintf(stderr, "Invalid body length field\n");
            return;
        }
    }

    char *endptr;
    errno = 0;

    unsigned long body_length = strtoul(header + 2, &endptr, 10);

    if (errno != 0 || *endptr != '\0' ||
        body_length > MAX_BODY_LEN ||
        body_length != JOB_BODY_LEN)
    {
        fprintf(stderr, "Invalid job body length\n");
        return;
    }

    // 3. Receive complete body
    result = recv_all(tcp_fd, body, body_length);

    if (result <= 0)
    {
        fprintf(stderr, "Incomplete job body received\n");
        return;
    }

    // 4. Decode body
    const unsigned char *ptr = body;

    Job *job = calloc(1, sizeof(Job));

    if (job == NULL)
    {
        perror("calloc");
        return;
    }

    job->job_id = read_u32(&ptr);

    memcpy(job->path, ptr, MAX_PATH_LEN);
    ptr += MAX_PATH_LEN;

    job->path[MAX_PATH_LEN - 1] = '\0';

    job->cores       = read_u32(&ptr);
    job->ram_mb      = read_u32(&ptr);
    job->gpu         = read_u32(&ptr);
    job->time_sec    = read_u32(&ptr);
    job->prio        = read_u32(&ptr);
    job->preemptible = read_u32(&ptr);
    job->every_sec   = read_u32(&ptr);
    job->group_id    = read_u32(&ptr);
    job->ndeps       = read_u32(&ptr);

    if (job->ndeps > MAX_DEPS)
    {
        fprintf(stderr, "Invalid dependency count\n");
        free(job);
        return;
    }

    for (int i = 0; i < MAX_DEPS; i++)
        job->dep_ids[i] = read_u32(&ptr);

    for (int i = 0; i < MAX_DEPS; i++)
        job->dep_groups[i] = read_u32(&ptr);

    job->ndep_groups = read_u32(&ptr);

    if (job->ndep_groups > MAX_DEPS)
    {
        fprintf(stderr, "Invalid dependency group count\n");
        free(job);
        return;
    }

    // 5. Initialize execution fields
    job->pid = -1;
    job->output_fd = -1;
    job->status = JOB_RECEIVED;

    // The path is the executable path for now.
    job->executable_path = strdup(job->path);

    if (job->executable_path == NULL)
    {
        perror("strdup");
        free(job);
        return;
    }

    // No separate arguments in the current protocol.
    job->argv = calloc(2, sizeof(char *));

    if (job->argv == NULL)
    {
        perror("calloc");
        free(job->executable_path);
        free(job);
        return;
    }

    job->argv[0] = strdup(job->path);

    if (job->argv[0] == NULL)
    {
        perror("strdup");
        free(job->argv);
        free(job->executable_path);
        free(job);
        return;
    }

    job->argc = 1;

    // 6. Add to worker's job list
    add_job(worker, job);

    printf("[WORKER %d] Job %u received and added to job list\n",
           worker->worker_id, job->job_id);
}
