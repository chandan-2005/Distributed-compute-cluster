#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <grp.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/wait.h>

#include "execution.h"
#include "../common/log.h"

static int create_job_directory(Job *job, char *dir, size_t size)
{
    int n = snprintf(dir, size, "/tmp/osn_job_%u", job->job_id);

    if (n < 0 || (size_t)n >= size)
        return -1;

    if (mkdir(dir, 0700) < 0)
        return -1;

    return 0;
}

static void drop_privileges(int worker_id)
{
    if (geteuid() != 0)
    {
        log_line("[WORKER %d]",
                 "WARNING: Not running as root. Jobs will run without privilege dropping.",
                 worker_id);
        return;
    }

    struct passwd *pw = getpwnam("nobody");

    if (pw == NULL)
        _exit(126);

    if (chown(".", pw->pw_uid, pw->pw_gid) < 0)
        _exit(126);

    if (setgid(pw->pw_gid) < 0)
        _exit(126);

    if (setuid(pw->pw_uid) < 0)
        _exit(126);
}

static void apply_limits(Job *job)
{
    struct rlimit limit;

    limit.rlim_cur = job->time_sec;
    limit.rlim_max = job->time_sec;

    if (setrlimit(RLIMIT_CPU, &limit) < 0)
        _exit(126);

    limit.rlim_cur = (rlim_t)job->ram_mb * 1024 * 1024;
    limit.rlim_max = limit.rlim_cur;

    if (setrlimit(RLIMIT_AS, &limit) < 0)
    {
#ifdef __linux__
        _exit(126);
#endif
    }

    limit.rlim_cur = 64;
    limit.rlim_max = 64;

    if (setrlimit(RLIMIT_NPROC, &limit) < 0)
    {
#ifdef __linux__
        _exit(126);
#endif
    }
}

static void redirect_output(void)
{
    int fd = open("output.log", O_WRONLY | O_CREAT | O_TRUNC, 0600);

    if (fd < 0)
        _exit(126);

    if (dup2(fd, STDOUT_FILENO) < 0)
        _exit(126);

    if (dup2(fd, STDERR_FILENO) < 0)
        _exit(126);

    if (fd > STDERR_FILENO)
        close(fd);
}

int execute_job(Job *job, int worker_id)
{
    if (job == NULL)
        return -1;

    log_line("[WORKER %d]",
             "Job %u RECEIVED -> STARTING.",
             worker_id, job->job_id);

    job->status = JOB_STARTING;

    char job_dir[PATH_MAX];

    if (create_job_directory(job, job_dir, sizeof(job_dir)) < 0)
    {
        log_line("[WORKER %d]",
                 "Job %u STARTING -> FAILED (directory creation).",
                 worker_id, job->job_id);

        perror("mkdir");
        job->status = JOB_FAILED;
        return -1;
    }

    pid_t pid = fork();

    if (pid < 0)
    {
        log_line("[WORKER %d]",
                 "Job %u STARTING -> FAILED (fork).",
                 worker_id, job->job_id);

        perror("fork");
        rmdir(job_dir);
        job->status = JOB_FAILED;
        return -1;
    }

    if (pid == 0)
    {
        if (chdir(job_dir) < 0)
            _exit(126);

        drop_privileges(worker_id);

        apply_limits(job);

        redirect_output();

        execvp(job->path, job->argv);

        _exit(127);
    }

    job->pid = pid;
    job->status = JOB_RUNNING;

    log_line("[WORKER %d]",
             "Job %u STARTING -> RUNNING (PID: %d).",
             worker_id, job->job_id, pid);

    return 0;
}
