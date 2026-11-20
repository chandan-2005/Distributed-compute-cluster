#include <sys/types.h>
#include <sys/socket.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <arpa/inet.h>

#include "job.h"
#include "../common/log.h"

#define JOB_BODY_LEN (sizeof(uint32_t) + MAX_PATH_LEN + \
                      (9 * sizeof(uint32_t)) + \
                      (2 * MAX_DEPS * sizeof(uint32_t)) + \
                      sizeof(uint32_t))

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

static int decode_job(WorkerState *worker,
                      const unsigned char *body)
{
    const unsigned char *ptr = body;

    Job *job = calloc(1, sizeof(Job));

    if (!job)
    {
        log_line("[WORKER %d]",
                 "Memory allocation failed while receiving job.",
                 worker->worker_id);
        return -1;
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
        goto invalid;

    for (int i = 0; i < MAX_DEPS; i++)
        job->dep_ids[i] = read_u32(&ptr);

    for (int i = 0; i < MAX_DEPS; i++)
        job->dep_groups[i] = read_u32(&ptr);

    job->ndep_groups = read_u32(&ptr);

    if (job->ndep_groups > MAX_DEPS)
        goto invalid;

    job->pid = -1;
    job->output_fd = -1;
    job->status = JOB_RECEIVED;

    job->executable_path = strdup(job->path);

    if (!job->executable_path)
        goto allocation_error;

    job->argv = calloc(2, sizeof(char *));

    if (!job->argv)
        goto allocation_error;

    job->argv[0] = strdup(job->path);

    if (!job->argv[0])
        goto allocation_error;

    job->argc = 1;

    add_job(worker, job);

    log_line("[WORKER %d]",
             "Job %u received and added to job list (RECEIVED).",
             worker->worker_id, job->job_id);

    return 1;

invalid:
    log_line("[WORKER %d]",
             "Invalid job fields received.",
             worker->worker_id);

    free(job);
    return -1;

allocation_error:
    log_line("[WORKER %d]",
             "Memory allocation failed while preparing job.",
             worker->worker_id);

    free(job->argv ? job->argv[0] : NULL);
    free(job->argv);
    free(job->executable_path);
    free(job);

    return -1;
}

static int process_frames(WorkerState *worker)
{
    while (worker->rx_used >= HEADER_LEN)
    {
        unsigned char *buffer = worker->rx_buffer;

        if (buffer[0] != 'J' || buffer[1] != '|')
        {
            log_line("[WORKER %d]",
                     "Invalid message header received.",
                     worker->worker_id);
            return -1;
        }

        char header[HEADER_LEN + 1];

        memcpy(header, buffer, HEADER_LEN);
        header[HEADER_LEN] = '\0';

        for (int i = 2; i < HEADER_LEN; i++)
        {
            if (header[i] < '0' || header[i] > '9')
            {
                log_line("[WORKER %d]",
                         "Non-numeric job frame length.",
                         worker->worker_id);
                return -1;
            }
        }

        char *endptr;
        errno = 0;

        unsigned long body_length =
            strtoul(header + 2, &endptr, 10);

        if (errno != 0 ||
            *endptr != '\0' ||
            body_length > MAX_BODY_LEN ||
            body_length != JOB_BODY_LEN)
        {
            log_line("[WORKER %d]",
                     "Invalid job body length.",
                     worker->worker_id);
            return -1;
        }

        size_t frame_length = HEADER_LEN + body_length;

        if (worker->rx_used < frame_length)
            return 1;

        if (decode_job(worker, buffer + HEADER_LEN) < 0)
            return -1;

        worker->rx_used -= frame_length;

        memmove(worker->rx_buffer,
                worker->rx_buffer + frame_length,
                worker->rx_used);
    }

    return 1;
}

int create_job_listener(WorkerState *worker)
{
    while (1)
    {
        if (process_frames(worker) < 0)
            return -1;

        size_t available =
            MAX_FRAME_LEN - worker->rx_used;

        if (available == 0)
        {
            log_line("[WORKER %d]",
                     "Receive buffer full. Cannot accept more data.",
                     worker->worker_id);
            return -1;
        }

        ssize_t n = recv(worker->scheduler_fd,
                         worker->rx_buffer + worker->rx_used,
                         available,
                         MSG_DONTWAIT);

        if (n > 0)
        {
            worker->rx_used += (size_t)n;
            continue;
        }

        if (n == 0)
        {
            log_line("[WORKER %d]",
                     "Scheduler closed the connection.",
                     worker->worker_id);
            return 0;
        }

        if (errno == EINTR)
            continue;

        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return 1;

        log_line("[WORKER %d]",
                 "Socket receive failed: %s.",
                 worker->worker_id, strerror(errno));

        return -1;
    }
}
