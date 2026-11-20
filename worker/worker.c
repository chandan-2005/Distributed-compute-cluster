#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#include <poll.h>
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>

#include "args.h"
#include "execution.h"
#include "discovery.h"
#include "job.h"
#include "../common/common.h"
#include "../common/net.h"

#define DISCOVERY_REQUEST "WORKER_DISCOVER"
#define ATTEMPTS 3
#define WAIT_TIME 2

#define MAX_POLL_FDS 128
#define MONITOR_INTERVAL 500 // milliseconds

int handle_scheduler_message(WorkerState *worker)
{
    Job *new_job = NULL;

    int result = create_job_listener(worker, &new_job);

    if (result <= 0)
        return result;

    if (execute_job(new_job) < 0)
        return -1;

    return 1;
}

// --------------------------------------------------
// Monitor child processes
// --------------------------------------------------

void monitor_jobs(WorkerState *worker)
{
    Job *job = worker->jobs;

    while (job != NULL)
    {
        if (job->pid > 0 &&
            job->status == JOB_RUNNING)
        {
            int status;

            pid_t result = waitpid(job->pid, &status, WNOHANG);

            if (result == job->pid)
            {
                // TODO:
                // Read remaining output.
                // Determine exit status.
                // Send completion message.
                // Mark job completed/failed.
            }
            else if (result < 0 && errno != EINTR)
            {
                perror("waitpid");
            }

            // TODO:
            // Check wall-clock deadline.
            // Check memory limit.
            // Forward newly generated output.
        }

        job = job->next;
    }
}

// --------------------------------------------------
// Send heartbeat (Milestone 2)
// --------------------------------------------------

void send_heartbeat(WorkerState *worker)
{
    // TODO:
    // Send worker resource usage and job telemetry.
}

// --------------------------------------------------
// Handle admin commands (Milestone 2)
// --------------------------------------------------

void handle_admin_commands(WorkerState *worker)
{
    // TODO:
    // Read commands from stdin.
    // Handle graceful draining.
}

// --------------------------------------------------
// Main Worker event loop
// --------------------------------------------------

void worker_event_loop(WorkerState *worker)
{
    struct pollfd fds[2];

    while (1)
    {
        // Monitor Scheduler socket and stdin.
        fds[0].fd = worker->scheduler_fd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;

        fds[1].fd = STDIN_FILENO;
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        int ready = poll(fds, 2, MONITOR_INTERVAL);

        if (ready < 0)
        {
            if (errno == EINTR)
                continue;

            perror("poll");
            break;
        }

        // 1. Scheduler communication
        if (fds[0].revents & POLLIN)
        {
            int result = handle_scheduler_message(worker);

            if (result <= 0)
            {
                printf("Scheduler connection lost or protocol error\n");
                break;
            }
        }

        // 2. Scheduler connection failure
        if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL))
        {
            printf("Scheduler connection lost\n");

            // TODO:
            // Kill running jobs.
            // Close old socket.
            // Rediscover Scheduler.
            // Reconnect and register with a new Worker ID.

            break;
        }

        // 3. Admin commands (M2)
        if (fds[1].revents & POLLIN)
        {
            handle_admin_commands(worker);
        }

        // 4. Monitor all running jobs
        monitor_jobs(worker);

        // 5. Heartbeat (M2)
        // Check whether heartbeat deadline has arrived.
        // send_heartbeat(worker);
    }
}

// --------------------------------------------------
// Main
// --------------------------------------------------
int main(int argc, char *argv[])
{
    WorkerConfig config;

    if (parse_arguments(argc, argv, &config) != 0)
        return 1;

    WorkerState worker = {
        .worker_id = -1,
        .scheduler_fd = -1,
        .jobs = NULL,
        .job_count = 0,
        .rx_used = 0};

    int tcp_fd = discovery(&config, &worker);

    if (tcp_fd < 0)
    {
        fprintf(stderr, "Unable to connect to Scheduler\n");
        return 1;
    }

    worker.scheduler_fd = tcp_fd;

    worker_event_loop(&worker);

    close(worker.scheduler_fd);

    return 0;
}