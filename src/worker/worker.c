#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <poll.h>
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <ctype.h>
#include <strings.h>

#include "worker.h"
#include "args.h"
#include "execution.h"
#include "cache.h"
#include "checkpoint.h"
#include "discovery.h"
#include "job.h"
#include "telemetry.h"
#include "pressure.h"
#include "common/protocol.h"
#include "common/common.h"
#include "common/net.h"
#include "common/log.h"

#define MONITOR_INTERVAL        500   /* poll timeout, ms                 */
#define OUTPUT_INTERVAL_MS      450   /* forward new output about this often */
#define OUTPUT_CHUNK            8192
#define OUTPUT_MAX_PER_TICK     (64 * 1024)
/* A job that writes faster than we can forward (an endless printf loop)
 * must not stall the worker: past this backlog only the tail is kept. */
#define OUTPUT_BACKLOG_LIMIT    (8 * 1024 * 1024)
#define OUTPUT_TAIL_KEEP        (1024 * 1024)
#define RECONNECT_TRIES         3
#define RECONNECT_DELAY_SEC     2

/* Worker event loop results. */
#define LOOP_FATAL    (-1)   /* local error                              */
#define LOOP_LOST       0    /* scheduler connection lost                */
#define LOOP_STOPPED    1    /* SIGTERM: kill the jobs and exit          */
#define LOOP_DRAINED    2    /* drain finished: all jobs done, exit      */

static volatile sig_atomic_t g_stop = 0;    /* SIGTERM: hard stop        */
static volatile sig_atomic_t g_drain = 0;   /* SIGINT (Ctrl+C): drain    */

static void handle_stop_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void handle_drain_signal(int sig)
{
    (void)sig;
    g_drain = 1;
}

// --------------------------------------------------
// Reporting to the scheduler
// --------------------------------------------------

static int send_output_chunk(WorkerState *worker,
                             uint32_t job_id,
                             const char *data,
                             uint32_t len)
{
    output_chunk_t hdr;

    hdr.job_id = job_id;
    hdr.len = len;

    return send_msg2(worker->scheduler_fd, MSG_W_OUTPUT,
                     &hdr, sizeof(hdr),
                     data, len);
}

/*
 * Sends whatever has been appended to output.log since the last call.
 * drain_all = 0: at most OUTPUT_MAX_PER_TICK bytes (periodic forwarding).
 * drain_all = 1: everything that is left (the job has ended).
 * Returns -1 only if the scheduler connection failed.
 */
static int forward_output(WorkerState *worker, Job *job, int drain_all)
{
    if (job->output_fd < 0)
        return 0;

    /* Runaway writer: skip ahead, keeping the last OUTPUT_TAIL_KEEP bytes
     * (the scheduler only retains the last 64 KB anyway).  Without this a
     * final drain could block the event loop long enough for the
     * scheduler to declare the worker dead. */
    struct stat st;

    if (fstat(job->output_fd, &st) == 0 &&
        st.st_size - job->output_offset > OUTPUT_BACKLOG_LIMIT) {

        off_t resume = st.st_size - OUTPUT_TAIL_KEEP;
        long long skipped = (long long)(resume - job->output_offset);
        char note[96];

        int len = snprintf(note, sizeof(note),
                           "\n[... %lld bytes of output skipped ...]\n",
                           skipped);

        if (send_output_chunk(worker, job->job_id,
                              note, (uint32_t)len) < 0)
            return -1;

        job->output_offset = resume;

        log_worker(worker->worker_id,
                   "Job %u: output backlog too large, skipped %lld bytes.",
                   job->job_id, skipped);
    }

    char buffer[OUTPUT_CHUNK];
    size_t budget = drain_all ? SIZE_MAX : OUTPUT_MAX_PER_TICK;

    while (budget > 0) {
        size_t want = sizeof(buffer);

        if (want > budget)
            want = budget;

        ssize_t n = pread(job->output_fd, buffer, want,
                          job->output_offset);

        if (n < 0) {
            if (errno == EINTR)
                continue;

            log_worker(worker->worker_id,
                       "Job %u: cannot read output: %s",
                       job->job_id, strerror(errno));
            return 0;
        }

        if (n == 0)
            break;

        if (send_output_chunk(worker, job->job_id,
                              buffer, (uint32_t)n) < 0)
            return -1;

        job->output_offset += n;

        if (!drain_all)
            budget -= (size_t)n;
    }

    return 0;
}

static int report_job_done(WorkerState *worker, Job *job)
{
    job_done_t done;

    memset(&done, 0, sizeof(done));

    done.job_id = job->job_id;
    switch (job->status) {
    case WJOB_COMPLETED: done.final_state = JOB_COMPLETED; break;
    case WJOB_CANCELLED: done.final_state = JOB_CANCELLED; break;
    default:             done.final_state = JOB_FAILED;    break;
    }
    done.exit_code = job->exit_code;
    done.term_signal = job->term_signal;
    done.peak_ram_mb = job->peak_ram_mb;

    snprintf(done.diagnosis, sizeof(done.diagnosis), "%s",
             job->diagnosis);

    return send_msg(worker->scheduler_fd, MSG_W_JOB_DONE,
                    &done, sizeof(done));
}

/*
 * Last step of a job's life: send the remaining output, send the final
 * report, delete /tmp/osn_job_<id> and forget the job.
 */
static int finalize_job(WorkerState *worker, Job *job)
{
    if (forward_output(worker, job, 1) < 0)
        return -1;

    if (report_job_done(worker, job) < 0)
        return -1;

    log_worker(worker->worker_id,
               "Job %u final report sent (%s).",
               job->job_id,
               job->status == WJOB_COMPLETED ? "COMPLETED" :
               job->status == WJOB_CANCELLED ? "CANCELLED" : "FAILED");

    cleanup_job_directory(job);
    remove_job(worker, job);

    return 0;
}

// --------------------------------------------------
// Crash diagnosis
// --------------------------------------------------

static const char *signal_description(int sig)
{
    switch (sig) {
    case SIGSEGV: return "SIGSEGV - Segmentation Fault";
    case SIGFPE:  return "SIGFPE - Floating Point Exception";
    case SIGABRT: return "SIGABRT - Aborted";
    case SIGBUS:  return "SIGBUS - Bus Error";
    case SIGILL:  return "SIGILL - Illegal Instruction";
    case SIGKILL: return "SIGKILL - Killed";
    case SIGTERM: return "SIGTERM - Terminated";
    case SIGINT:  return "SIGINT - Interrupted";
    case SIGHUP:  return "SIGHUP - Hangup";
    case SIGPIPE: return "SIGPIPE - Broken Pipe";
    case SIGXCPU: return "SIGXCPU - CPU Time Limit Exceeded";
    case SIGXFSZ: return "SIGXFSZ - File Size Limit Exceeded";
    case SIGQUIT: return "SIGQUIT - Quit";
    case SIGTRAP: return "SIGTRAP - Trace/Breakpoint Trap";
    case SIGALRM: return "SIGALRM - Alarm Clock";
    case SIGSYS:  return "SIGSYS - Bad System Call";
    default: {
        const char *name = strsignal(sig);
        return name != NULL ? name : "Unknown signal";
    }
    }
}

/*
 * When the worker itself killed the job (wall-clock timeout, memory
 * limit, cancellation, preemption, migration) it already knows why, so
 * it reports that reason instead of a signal number (Section 5E).
 * A job that hit RLIMIT_CPU dies of SIGXCPU: that is the same timeout.
 * Returns 1 and fills `out` if a reason applies, 0 otherwise.
 */
static int describe_worker_kill(const Job *job, int sig,
                                char *out, size_t size)
{
    if (job->kill_reason == KILL_TIMEOUT || sig == SIGXCPU) {
        snprintf(out, size, "Wall-clock timeout exceeded (%us limit)",
                 job->time_sec);
        return 1;
    }

    switch (job->kill_reason) {
    case WORKER_KILL_MEMORY:
        snprintf(out, size, "Memory limit exceeded (%uMB limit)",
                 job->ram_mb);
        return 1;
    case WORKER_KILL_PROCESSES:
        snprintf(out, size, "Resources exceeded (too many processes, limit 64)");
        return 1;
    case KILL_CANCEL:
        snprintf(out, size, "Cancelled by user request");
        return 1;
    case KILL_PREEMPT:
        snprintf(out, size, "Preempted by a higher-priority job");
        return 1;
    case KILL_MIGRATE:
        snprintf(out, size, "Migrated to another worker");
        return 1;
    default:
        return 0;
    }
}

/* Turns a waitpid() status into the job's final state + diagnosis. */
static void record_exit(WorkerState *worker, Job *job, int status)
{
    if (WIFEXITED(status)) {

        job->exit_code = WEXITSTATUS(status);
        job->term_signal = 0;

        if (job->exit_code == 0) {
            job->status = WJOB_COMPLETED;
            job->diagnosis[0] = '\0';

            log_worker(worker->worker_id,
                       "Job %u RUNNING -> COMPLETED",
                       job->job_id);
            return;
        }

        job->status = WJOB_FAILED;

        if (job->exit_code == 127)
            snprintf(job->diagnosis, sizeof(job->diagnosis),
                     "Exited with code 127 (command not found)");
        else if (job->exit_code == 126)
            snprintf(job->diagnosis, sizeof(job->diagnosis),
                     "Exited with code 126 (job could not be set up: "
                     "permissions, limits or privilege drop failed)");
        else if (!describe_worker_kill(job, 0, job->diagnosis,
                                       sizeof(job->diagnosis)))
            snprintf(job->diagnosis, sizeof(job->diagnosis),
                     "Exited with code %d", job->exit_code);
    }
    else if (WIFSIGNALED(status)) {

        int sig = WTERMSIG(status);

        job->status = WJOB_FAILED;
        job->exit_code = -1;
        job->term_signal = sig;

        if (!describe_worker_kill(job, sig, job->diagnosis,
                                  sizeof(job->diagnosis)))
            snprintf(job->diagnosis, sizeof(job->diagnosis),
                     "Terminated by signal %d (%s)",
                     sig, signal_description(sig));
    }
    else {
        job->status = WJOB_FAILED;
        job->exit_code = -1;
        job->term_signal = 0;
        snprintf(job->diagnosis, sizeof(job->diagnosis),
                 "Job ended abnormally");
    }

    log_worker(worker->worker_id,
               "Job %u RUNNING -> FAILED (%s)",
               job->job_id, job->diagnosis);
}

// --------------------------------------------------
// Handle incoming scheduler messages
// --------------------------------------------------

int handle_scheduler_message(WorkerState *worker)
{
    int result = create_job_listener(worker);

    if (result <= 0)
        return result;

    /*
     * A job is RECEIVED once its assignment (and, for files, its binary)
     * has fully arrived.  Start every such job.  Jobs still waiting for
     * their binary are left alone until it shows up.
     */

    for (Job *job = worker->jobs; job != NULL; job = job->next) {

        if (job->status == WJOB_RECEIVED) {

            if (execute_job(job, worker->worker_id) < 0) {
                log_worker(worker->worker_id,
                           "Job %u failed to start",
                           job->job_id);
            }
        }
    }

    return 1;
}

// --------------------------------------------------
// Monitor child processes
// --------------------------------------------------

/* Wall-clock deadline (all platforms) and RSS limit (macOS only).
 * Returns 1 if it just killed the job, 0 otherwise. */
static int enforce_limits(WorkerState *worker, Job *job, long long now)
{
    if (job->kill_reason != 0)
        return 0;   /* already killed, waiting to be reaped */

    if (job->time_sec > 0 &&
        now - job->start_ms >= (long long)job->time_sec * 1000) {

        job->kill_reason = KILL_TIMEOUT;

        log_worker(worker->worker_id,
                   "Job %u exceeded its %us wall-clock limit.",
                   job->job_id, job->time_sec);

        kill_job_process(job, worker->worker_id);
        return 1;
    }

#ifdef __linux__
    /* RLIMIT_AS only makes malloc() fail, so a job that ignores that and keeps
     * running is caught here when it sits against its limit. */
    if (job_memory_exhausted(job)) {

        job->kill_reason = WORKER_KILL_MEMORY;

        log_worker(worker->worker_id,
                   "Job %u exceeded its %uMB memory limit.",
                   job->job_id, job->ram_mb);

        kill_job_process(job, worker->worker_id);
        return 1;
    }

    if (job_group_size(job->pid) >= PROCESS_PRESSURE) {

        job->kill_reason = WORKER_KILL_PROCESSES;

        log_worker(worker->worker_id,
                   "Job %u exceeded the process limit.", job->job_id);

        kill_job_process(job, worker->worker_id);
        return 1;
    }
#endif

#ifdef __APPLE__
    /* macOS ignores RLIMIT_AS, so watch resident memory instead.
     * cur_ram_mb (rounded up) was refreshed by update_job_telemetry()
     * at the start of this tick, so this is "resident > ram" exactly. */
    if (job->cur_ram_mb > job->ram_mb) {

        job->kill_reason = WORKER_KILL_MEMORY;

        log_worker(worker->worker_id,
                   "Job %u exceeded its %uMB memory limit.",
                   job->job_id, job->ram_mb);

        kill_job_process(job, worker->worker_id);
        return 1;
    }
#endif

    return 0;
}

/* Returns -1 only if the scheduler connection failed. */
int monitor_jobs(WorkerState *worker)
{
    long long now = now_ms();
    Job *job = worker->jobs;

    while (job != NULL) {

        /* finalize_job() may free the node, so remember the next one. */
        Job *next = job->next;

        if (job->status == WJOB_RUNNING && job->pid > 0) {

            /* Live RAM / page faults / CPU time for heartbeats and the
             * peak RAM.  Sampled before waitpid() so the last reading
             * before the job ends is not lost. */
            update_job_telemetry(job);

            int status = 0;

            pid_t result = waitpid(
                job->pid,
                &status,
                WNOHANG
            );

            if (result == job->pid) {

#ifdef __linux__
                /* A fork bomb usually exits as soon as fork() fails, while its
                 * children are still alive in the job's process group. */
                int group = 0;

                if (job->kill_reason == 0 && WIFEXITED(status) &&
                    WEXITSTATUS(status) != 0)
                    group = job_group_size(job->pid);

                /* the user's whole process count also reflects a limit that was
                 * hit with zombies of an earlier job still around; on a shared
                 * (non-root) account other programs inflate it, so there the
                 * job must also have left several processes behind */
                if (job->kill_reason == 0 && WIFEXITED(status) &&
                    WEXITSTATUS(status) != 0 &&
                    (group >= PROCESS_PRESSURE ||
                     ((geteuid() == 0 || group >= 8) &&
                      user_process_count(job_run_uid()) >=
                          PROCESS_LIMIT_NEAR))) {
                    job->kill_reason = WORKER_KILL_PROCESSES;
                    log_worker(worker->worker_id,
                               "Job %u exceeded the process limit.",
                               job->job_id);
                    kill(-job->pid, SIGKILL);
                }
#endif
                record_exit(worker, job, status);
                job->pid = -1;
            }
            else if (result < 0 && errno != EINTR) {

                int saved = errno;

                job->status = WJOB_FAILED;
                job->exit_code = -1;
                job->pid = -1;

                snprintf(job->diagnosis, sizeof(job->diagnosis),
                         "Lost track of job process (%s)",
                         strerror(saved));

                log_worker(worker->worker_id,
                           "waitpid failed for job %u: %s",
                           job->job_id, strerror(saved));
            }
            else if (result == 0) {

                if (enforce_limits(worker, job, now)) {

                    /* SIGKILL cannot be ignored, so reap right away:
                     * the failure is then reported in this very tick
                     * instead of up to 500 ms later. */
                    do {
                        result = waitpid(job->pid, &status, 0);
                    } while (result < 0 && errno == EINTR);

                    if (result == job->pid) {
                        record_exit(worker, job, status);
                        job->pid = -1;
                    }
                }
            }
        }

        if (job->status == WJOB_RUNNING) {

            /* Forward newly written output roughly every 500 ms. */
            if (now - job->last_output_check_ms >= OUTPUT_INTERVAL_MS) {

                job->last_output_check_ms = now;

                if (forward_output(worker, job, 0) < 0)
                    return -1;

                if (check_checkpoint(worker, job) < 0)
                    return -1;
            }
        }
        else if (job->status == WJOB_COMPLETED ||
                 job->status == WJOB_FAILED ||
                 job->status == WJOB_CANCELLED) {

            if (finalize_job(worker, job) < 0)
                return -1;
        }

        job = next;
    }

    return 0;
}



// --------------------------------------------------
// Graceful draining (Section 9) and admin commands
// --------------------------------------------------

/*
 * Begins draining: tells the scheduler (MSG_W_DRAIN, no payload), which
 * marks this worker DRAINING and stops assigning it jobs.  The event loop
 * keeps heartbeating and monitoring, and exits once no jobs are left.
 * Both the "drain" command and Ctrl+C end up here.
 */
static void start_drain(WorkerState *worker)
{
    if (worker->draining) {
        log_worker(worker->worker_id,
                   "Already draining (%d active jobs).", worker->job_count);
        return;
    }

    worker->draining = 1;

    log_worker(worker->worker_id, "Draining initiated locally.");

    if (send_msg(worker->scheduler_fd, MSG_W_DRAIN, NULL, 0) < 0)
        log_worker(worker->worker_id,
                   "Could not tell the scheduler about the drain: %s",
                   strerror(errno));

    log_worker(worker->worker_id,
               "Waiting for %d active job(s) to finish...",
               worker->job_count);
}

/* Runs one stdin line: only "drain" exists (there is deliberately no
 * client command for it). */
static void run_admin_command(WorkerState *worker, char *line)
{
    while (isspace((unsigned char)*line))
        line++;

    size_t len = strlen(line);

    while (len > 0 && isspace((unsigned char)line[len - 1]))
        line[--len] = '\0';

    if (len == 0)
        return;

    if (strcasecmp(line, "drain") == 0)
        start_drain(worker);
    else
        log_worker(worker->worker_id,
                   "Unknown admin command '%s' (available: drain).",
                   line);
}

void handle_admin_commands(WorkerState *worker)
{
    char buffer[256];

    /*
     * Always consume the input: leaving it unread would make poll()
     * return immediately forever (busy loop).
     */
    ssize_t n = read(STDIN_FILENO, buffer, sizeof(buffer) - 1);

    if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) {
        worker->stdin_open = 0;   /* EOF or closed stdin: stop polling it */
        return;
    }

    if (n < 0)
        return;

    buffer[n] = '\0';

    for (char *line = strtok(buffer, "\r\n"); line != NULL;
         line = strtok(NULL, "\r\n"))
        run_admin_command(worker, line);
}

// --------------------------------------------------
// Main Worker event loop
// --------------------------------------------------

/*
 * Returns LOOP_LOST if the scheduler connection was lost (caller
 * reconnects), LOOP_STOPPED if the worker was asked to stop (SIGTERM),
 * LOOP_DRAINED once a requested drain has finished, LOOP_FATAL on a
 * fatal local error.
 */
int worker_event_loop(WorkerState *worker)
{
    struct pollfd fds[2];

    //after a restart the scheduler learns what is still in the cache
    if (cache_send_report(worker) < 0)
        return LOOP_LOST;

    while (!g_stop) {

        /* Ctrl+C is handled exactly like the "drain" command. */
        if (g_drain && !worker->draining)
            start_drain(worker);

        fds[0].fd = worker->scheduler_fd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;

        /* A negative fd is ignored by poll(). */
        fds[1].fd = worker->stdin_open ? STDIN_FILENO : -1;
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        int ready = poll(
            fds,
            2,
            heartbeat_wait_ms(worker, MONITOR_INTERVAL)
        );

        if (ready < 0) {

            if (errno == EINTR)
                continue;

            log_worker(worker->worker_id,
                       "poll failed: %s",
                       strerror(errno));

            return LOOP_FATAL;
        }

        // Scheduler communication
        if (fds[0].revents & POLLIN) {

            int result = handle_scheduler_message(worker);

            if (result <= 0) {

                log_worker(worker->worker_id,
                           "Scheduler connection lost or protocol error");

                return LOOP_LOST;
            }
        }

        // Scheduler connection failure
        else if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {

            log_worker(worker->worker_id,
                       "Scheduler connection lost");

            return LOOP_LOST;
        }

        // Admin commands
        if (fds[1].revents & (POLLIN | POLLHUP | POLLNVAL)) {
            handle_admin_commands(worker);
        }

        // Monitor running jobs
        if (monitor_jobs(worker) < 0) {

            log_worker(worker->worker_id,
                       "Scheduler connection lost while reporting");

            return LOOP_LOST;
        }

        // Heartbeat (every HEARTBEAT_INTERVAL_SEC)
        maybe_send_heartbeat(worker);

        // Drain finished: every job has run, sent its output and report.
        if (worker->draining && worker->job_count == 0) {

            log_worker(worker->worker_id,
                       "Drain complete (%d active jobs). "
                       "Exiting gracefully.",
                       worker->job_count);

            return LOOP_DRAINED;
        }
    }

    return LOOP_STOPPED;
}

// --------------------------------------------------
// Connection teardown
// --------------------------------------------------

/*
 * Called whenever the connection ends: running jobs are killed (their
 * scheduler is gone), every job directory is removed, and the socket is
 * closed.  A reconnect registers as a brand-new worker.
 */
static void shutdown_connection(WorkerState *worker)
{
    for (Job *job = worker->jobs; job != NULL; job = job->next) {

        if (job->pid > 0) {

            kill_job_process(job, worker->worker_id);

            while (waitpid(job->pid, NULL, 0) < 0 && errno == EINTR)
                ;

            job->pid = -1;
        }

        cleanup_job_directory(job);
    }

    free_all_jobs(worker);

    if (worker->scheduler_fd >= 0) {
        close(worker->scheduler_fd);
        worker->scheduler_fd = -1;
    }

    worker->rx_used = 0;
    worker->worker_id = -1;
    worker->last_heartbeat_ms = 0;   /* first heartbeat is sent at once */
}

static void setup_signals(void)
{
    struct sigaction action;

    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_stop_signal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;   /* no SA_RESTART: poll() must wake up */

    /* SIGTERM: hard stop (kills the jobs). */
    sigaction(SIGTERM, &action, NULL);

    /* SIGINT (Ctrl+C): graceful drain, same as typing "drain". */
    action.sa_handler = handle_drain_signal;
    sigaction(SIGINT, &action, NULL);

    /* A dead scheduler must give send() an error, not kill the worker. */
    signal(SIGPIPE, SIG_IGN);
}

// --------------------------------------------------
// Main
// --------------------------------------------------

int main(int argc, char *argv[])
{
    WorkerConfig config;

    if (parse_arguments(argc, argv, &config) != 0)
        return 1;

    setup_signals();

    cache_init();

    if (geteuid() != 0) {
        log_worker(-1,
                   "WARNING: Not running as root. Jobs will run without "
                   "privilege dropping (run with sudo to enable it).");
    }

    WorkerState worker = {
        .worker_id = -1,
        .scheduler_fd = -1,
        .jobs = NULL,
        .job_count = 0,
        .rx_buffer = NULL,
        .rx_used = 0,
        .rx_cap = 0,
        .stdin_open = 1
    };

    int exit_code = 0;
    int connected_before = 0;

    for (;;) {

        /*
         * The first connection gets a single discovery round.  After a
         * lost connection, keep trying for a while: the scheduler may be
         * restarting.
         */
        int tries = connected_before ? RECONNECT_TRIES : 1;
        int tcp_fd = -1;

        for (int t = 0; t < tries && !g_stop && !g_drain; t++) {

            tcp_fd = discovery(&config, &worker);

            if (tcp_fd >= 0)
                break;

            if (t + 1 < tries)
                sleep(RECONNECT_DELAY_SEC);
        }

        if (g_stop)
            break;

        if (tcp_fd < 0 && g_drain) {

            log_worker(-1,
                       "Drain requested before connecting: nothing to "
                       "drain. Exiting.");
            break;
        }

        if (tcp_fd < 0) {

            log_worker(-1,
                       "Unable to discover or connect to scheduler. "
                       "Exiting.");

            exit_code = 1;
            break;
        }

        connected_before = 1;

        log_worker(worker.worker_id, "Heartbeat active. Waiting for jobs...");

        int result = worker_event_loop(&worker);

        if (result == LOOP_STOPPED)
            log_worker(worker.worker_id,
                       "Stop requested. Killing running jobs and "
                       "exiting.");

        /* For LOOP_DRAINED there are no jobs left: this just closes the
         * socket, which is how the scheduler sees the worker leave. */
        shutdown_connection(&worker);

        if (result == LOOP_LOST && !worker.draining) {
            log_worker(-1, "Connection lost. Looking for the scheduler "
                           "again...");
            continue;
        }

        /* A draining worker whose connection dropped does not come back:
         * its jobs were killed (the scheduler reschedules them). */
        if (result == LOOP_LOST)
            log_worker(-1, "Connection lost while draining. Exiting.");

        exit_code = (result == LOOP_FATAL) ? 1 : 0;
        break;
    }

    shutdown_connection(&worker);
    free(worker.rx_buffer);

    return exit_code;
}