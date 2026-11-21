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
#include "../common/log.h"

#define MONITOR_INTERVAL 500

// --------------------------------------------------
// Handle incoming scheduler messages
// --------------------------------------------------

int handle_scheduler_message(WorkerState *worker)
{
    Job *old_head = worker->jobs;

    int result = create_job_listener(worker);

    if (result <= 0)
        return result;

    /*
     * Newly received jobs are inserted at the head
     * of the linked list.
     *
     * Execute every job received during this call.
     */

    Job *job = worker->jobs;

    while (job != NULL && job != old_head) {

        if (job->status == JOB_RECEIVED) {

            log_line("[WORKER]",
                     "Job %u received; starting execution",
                     job->job_id);

            if (execute_job(job,worker->worker_id) < 0) {
                log_line("[WORKER]",
                         "Job %u failed to start",
                         job->job_id);
            }
        }

        job = job->next;
    }

    return 1;
}

// --------------------------------------------------
// Monitor child processes
// --------------------------------------------------

void monitor_jobs(WorkerState *worker)
{
    Job *job = worker->jobs;

    while (job != NULL) {

        if (job->pid > 0 &&
            job->status == JOB_RUNNING) {

            int status;

            pid_t result = waitpid(
                job->pid,
                &status,
                WNOHANG
            );

            if (result == job->pid) {

                if (WIFEXITED(status) &&
                    WEXITSTATUS(status) == 0) {

                    job->status = JOB_COMPLETED;

                    log_line("[WORKER]",
                             "Job %u RUNNING -> COMPLETED",
                             job->job_id);
                }
                else {

                    job->status = JOB_FAILED;

                    if (WIFEXITED(status)) {
                        log_line("[WORKER]",
                                 "Job %u RUNNING -> FAILED (exit code %d)",
                                 job->job_id,
                                 WEXITSTATUS(status));
                    }
                    else if (WIFSIGNALED(status)) {
                        log_line("[WORKER]",
                                 "Job %u RUNNING -> FAILED (signal %d)",
                                 job->job_id,
                                 WTERMSIG(status));
                    }
                    else {
                        log_line("[WORKER]",
                                 "Job %u RUNNING -> FAILED",
                                 job->job_id);
                    }
                }

                job->pid = -1;
            }
            else if (result < 0 && errno != EINTR) {

                log_line("[WORKER]",
                         "waitpid failed for job %u: %s",
                         job->job_id,
                         strerror(errno));
            }

            // TODO:
            // Check wall-clock deadline.
            // Forward newly generated output.
            // Send completion message.
        }

        job = job->next;
    }
}

// --------------------------------------------------
// Send heartbeat (Milestone 2)
// --------------------------------------------------

void send_heartbeat(WorkerState *worker)
{
    (void)worker;

    // TODO:
    // Send worker resource usage and job telemetry.
}

// --------------------------------------------------
// Handle admin commands (Milestone 2)
// --------------------------------------------------

void handle_admin_commands(WorkerState *worker)
{
    (void)worker;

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

    while (1) {

        fds[0].fd = worker->scheduler_fd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;

        fds[1].fd = STDIN_FILENO;
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        int ready = poll(
            fds,
            2,
            MONITOR_INTERVAL
        );

        if (ready < 0) {

            if (errno == EINTR)
                continue;

            log_line("[WORKER]",
                     "poll failed: %s",
                     strerror(errno));

            break;
        }

        // Scheduler communication
        if (fds[0].revents & POLLIN) {

            int result = handle_scheduler_message(worker);

            if (result <= 0) {

                log_line("[WORKER]",
                         "Scheduler connection lost or protocol error");

                break;
            }
        }

        // Scheduler connection failure
        if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {

            log_line("[WORKER]",
                     "Scheduler connection lost");

            // TODO:
            // Kill running jobs.
            // Close old socket.
            // Rediscover scheduler.
            // Reconnect and register with a new Worker ID.

            break;
        }

        // Admin commands
        if (fds[1].revents & POLLIN) {
            handle_admin_commands(worker);
        }

        // Monitor running jobs
        monitor_jobs(worker);

        // TODO:
        // Schedule and send heartbeats.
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
        .rx_used = 0
    };

    

    int tcp_fd = discovery(&config, &worker);

    if (tcp_fd < 0) {

        log_line("[WORKER]",
                 "Unable to discover or connect to scheduler. Exiting.");

        return 1;
    }

    worker.scheduler_fd = tcp_fd;

    log_line("[WORKER]", "Worker event loop started");

    worker_event_loop(&worker);

    if (worker.scheduler_fd >= 0)
        close(worker.scheduler_fd);

    return 0;
}
