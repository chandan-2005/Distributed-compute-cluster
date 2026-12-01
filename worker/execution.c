#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <limits.h>
#include <errno.h>
#include <dirent.h>
#include <pwd.h>
#include <grp.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/wait.h>

#include "execution.h"
#include "cache.h"
#include "checkpoint.h"
#include "../common/common.h"
#include "../common/log.h"

#define OUTPUT_FILE "output.log"

// --------------------------------------------------
// Helpers (parent side)
// --------------------------------------------------

static void fail_job(Job *job, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void fail_job(Job *job, const char *fmt, ...)
{
    va_list args;

    job->status = WJOB_FAILED;
    job->exit_code = -1;
    job->term_signal = 0;

    va_start(args, fmt);
    vsnprintf(job->diagnosis, sizeof(job->diagnosis), fmt, args);
    va_end(args);
}

static void remove_tree(const char *path)
{
    DIR *dir = opendir(path);

    if (dir != NULL) {
        struct dirent *entry;

        while ((entry = readdir(dir)) != NULL) {
            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0)
                continue;

            char child[PATH_MAX];
            int n = snprintf(child, sizeof(child), "%s/%s",
                             path, entry->d_name);

            if (n < 0 || (size_t)n >= sizeof(child))
                continue;

            struct stat st;

            if (lstat(child, &st) < 0)
                continue;

            if (S_ISDIR(st.st_mode))
                remove_tree(child);
            else
                unlink(child);
        }

        closedir(dir);
    }

    rmdir(path);
}

void cleanup_job_directory(Job *job)
{
    if (job == NULL || job->job_dir[0] == '\0')
        return;

    remove_tree(job->job_dir);
    job->job_dir[0] = '\0';
}

static int create_job_directory(Job *job)
{
    int n = snprintf(job->job_dir, sizeof(job->job_dir),
                     "/tmp/osn_job_%u", job->job_id);

    if (n < 0 || (size_t)n >= sizeof(job->job_dir)) {
        job->job_dir[0] = '\0';
        errno = ENAMETOOLONG;
        return -1;
    }

    if (mkdir(job->job_dir, 0700) == 0)
        return 0;

    if (errno != EEXIST) {
        int saved = errno;
        job->job_dir[0] = '\0';
        errno = saved;
        return -1;
    }

    /* Leftover from an earlier attempt or a crashed worker. */
    remove_tree(job->job_dir);

    if (mkdir(job->job_dir, 0700) < 0) {
        int saved = errno;
        job->job_dir[0] = '\0';
        errno = saved;
        return -1;
    }

    return 0;
}

/* Writes the received binary into the job directory and points
 * execvp() at that copy.  PATH commands (is_file == 0) are left alone. */
static int stage_binary(Job *job)
{
    if (!job->is_file)
        return 0;

    if ((job->binary == NULL && !job->from_cache) ||
        job->exec_name[0] == '\0') {
        fail_job(job, "Executable was not received");
        return -1;
    }

    char file_path[PATH_MAX];
    int n = snprintf(file_path, sizeof(file_path), "%s/%s",
                     job->job_dir, job->exec_name);

    if (n < 0 || (size_t)n >= sizeof(file_path)) {
        fail_job(job, "Executable path too long");
        return -1;
    }

    if (job->from_cache) {
        char source[PATH_MAX];

        if (cache_find(job->sha, source, sizeof(source)) < 0) {
            fail_job(job, "Cached program %.8s... has disappeared",
                     job->sha);
            return -1;
        }

        if (cache_copy(source, file_path) < 0) {
            fail_job(job, "Could not copy the cached program: %s",
                     strerror(errno));
            return -1;
        }

        goto point_at_copy;
    }

    int fd = open(file_path, O_WRONLY | O_CREAT | O_EXCL, 0755);

    if (fd < 0) {
        fail_job(job, "Could not create executable copy: %s",
                 strerror(errno));
        return -1;
    }

    size_t written = 0;

    while (written < job->binary_size) {
        ssize_t w = write(fd, job->binary + written,
                          job->binary_size - written);

        if (w < 0) {
            if (errno == EINTR)
                continue;

            int saved = errno;
            close(fd);
            fail_job(job, "Could not write executable copy: %s",
                     strerror(saved));
            return -1;
        }

        written += (size_t)w;
    }

    fchmod(fd, 0755);   /* independent of the umask */
    close(fd);

    free(job->binary);
    job->binary = NULL;
    job->binary_size = 0;

point_at_copy:
    /* Run the copy that now lives in the job directory (cwd). */
    char relative[MAX_PATH_LEN + 3];

    snprintf(relative, sizeof(relative), "./%s", job->exec_name);

    char *exec_copy = strdup(relative);
    char *argv0_copy = strdup(relative);

    if (!exec_copy || !argv0_copy) {
        free(exec_copy);
        free(argv0_copy);
        fail_job(job, "Out of memory preparing executable");
        return -1;
    }

    free(job->executable_path);
    job->executable_path = exec_copy;

    free(job->argv[0]);
    job->argv[0] = argv0_copy;

    return 0;
}

/* Created by the parent so it can read it (pread) from the first tick. */
static int open_output_file(Job *job)
{
    char file_path[PATH_MAX];
    int n = snprintf(file_path, sizeof(file_path), "%s/%s",
                     job->job_dir, OUTPUT_FILE);

    if (n < 0 || (size_t)n >= sizeof(file_path)) {
        fail_job(job, "Output path too long");
        return -1;
    }

    job->output_fd = open(file_path,
                          O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC,
                          0600);

    if (job->output_fd < 0) {
        fail_job(job, "Could not create output file: %s",
                 strerror(errno));
        return -1;
    }

    job->output_offset = 0;
    return 0;
}

// --------------------------------------------------
// Child side (between fork() and execvp())
// --------------------------------------------------

/* Steps 1 (chown) and 2 (drop privileges).  Only possible as root;
 * the worker already warned about this at startup. */
static void become_unprivileged(const Job *job)
{
    if (geteuid() != 0)
        return;

    struct passwd *pw = getpwnam("nobody");

    if (pw == NULL)
        _exit(126);

    /* The job directory, the executable copy and the output file must
     * belong to the unprivileged user so the job can use them. */
    if (chown(".", pw->pw_uid, pw->pw_gid) < 0)
        _exit(126);

    if (job->is_file &&
        chown(job->exec_name, pw->pw_uid, pw->pw_gid) < 0)
        _exit(126);

    if (chown(OUTPUT_FILE, pw->pw_uid, pw->pw_gid) < 0)
        _exit(126);

    //the job writes its checkpoints here, and reads a restored one
    if (chown(CHECKPOINT_DIR, pw->pw_uid, pw->pw_gid) < 0)
        _exit(126);

    if (chown(CHECKPOINT_DIR "/" CHECKPOINT_STATE,
              pw->pw_uid, pw->pw_gid) < 0 && errno != ENOENT)
        _exit(126);

    if (setgroups(0, NULL) < 0)
        _exit(126);

    if (setgid(pw->pw_gid) < 0)
        _exit(126);

    if (setuid(pw->pw_uid) < 0)
        _exit(126);
}

/* Steps 3, 4 and 5. */
static void apply_limits(const Job *job)
{
    struct rlimit limit;

    /* 3: CPU time.  Wall-clock is enforced by the worker.
     *
     * The soft limit (SIGXCPU) is the job's -time.  The hard limit one
     * second later is only a safety net: with soft == hard Linux skips
     * SIGXCPU and sends SIGKILL, which the worker could no longer tell
     * apart from any other kill (Section 5E wants "Wall-clock timeout
     * exceeded" for a CPU-bound job that hits its limit). */
    rlim_t seconds = job->time_sec > 0 ? job->time_sec : 1;

    limit.rlim_cur = seconds;
    limit.rlim_max = seconds + 1;

    if (setrlimit(RLIMIT_CPU, &limit) < 0)
        _exit(126);

    /* 4: address space (ignored by macOS, where the worker polls RSS). */
    limit.rlim_cur = (rlim_t)job->ram_mb * 1024 * 1024;
    limit.rlim_max = limit.rlim_cur;

    if (setrlimit(RLIMIT_AS, &limit) < 0)
    {
#ifdef __linux__
        _exit(126);
#endif
    }

    /* 5: fork-bomb guard (per user, shared by all jobs on this worker). */
    limit.rlim_cur = 64;
    limit.rlim_max = 64;

    if (setrlimit(RLIMIT_NPROC, &limit) < 0)
    {
#ifdef __linux__
        _exit(126);
#endif
    }
}

static void redirect_io(void)
{
    int fd = open(OUTPUT_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0600);

    if (fd < 0)
        _exit(126);

    if (dup2(fd, STDOUT_FILENO) < 0)
        _exit(126);

    if (dup2(fd, STDERR_FILENO) < 0)
        _exit(126);

    if (fd > STDERR_FILENO)
        close(fd);

    /* Jobs must not read the worker's admin input. */
    int null_fd = open("/dev/null", O_RDONLY);

    if (null_fd >= 0) {
        dup2(null_fd, STDIN_FILENO);

        if (null_fd > STDERR_FILENO)
            close(null_fd);
    }
}

// --------------------------------------------------
// Public API
// --------------------------------------------------

int execute_job(Job *job, int worker_id)
{
    if (job == NULL)
        return -1;

    log_worker(worker_id, "Job %u ASSIGNED, forking...", job->job_id);

    job->status = WJOB_STARTING;

    if (create_job_directory(job) < 0)
    {
        int saved = errno;

        fail_job(job, "Could not create job directory: %s",
                 strerror(saved));

        log_worker(worker_id,
                   "Job %u STARTING -> FAILED (directory creation: %s).",
                   job->job_id, strerror(saved));
        return -1;
    }

    char ckpt_dir[PATH_MAX];

    checkpoint_path(job, ckpt_dir, sizeof(ckpt_dir));

    if (mkdir(ckpt_dir, 0700) < 0 || checkpoint_restore(job) < 0)
    {
        int saved = errno;

        fail_job(job, "Could not set up the checkpoint directory: %s",
                 strerror(saved));

        log_worker(worker_id,
                   "Job %u STARTING -> FAILED (checkpoint directory: %s).",
                   job->job_id, strerror(saved));
        return -1;
    }

    if (stage_binary(job) < 0 || open_output_file(job) < 0)
    {
        log_worker(worker_id,
                   "Job %u STARTING -> FAILED (%s).",
                   job->job_id, job->diagnosis);
        return -1;
    }

    pid_t pid = fork();

    if (pid < 0)
    {
        int saved = errno;

        fail_job(job, "Could not fork: %s", strerror(saved));

        log_worker(worker_id,
                   "Job %u STARTING -> FAILED (fork: %s).",
                   job->job_id, strerror(saved));
        return -1;
    }

    if (pid == 0)
    {
        /* Restore default signal behaviour for the job. */
        signal(SIGPIPE, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);

        /* Own process group: lets the worker kill the whole job tree and
         * keeps a terminal Ctrl+C from reaching jobs directly. */
        setpgid(0, 0);

        if (chdir(job->job_dir) < 0)
            _exit(126);

        char ckpt_path[PATH_MAX];

        checkpoint_path(job, ckpt_path, sizeof(ckpt_path));
        setenv("OSN_CHECKPOINT_DIR", ckpt_path, 1);

        become_unprivileged(job);

        apply_limits(job);

        redirect_io();

        execvp(job->executable_path, job->argv);

        _exit(127);
    }

    setpgid(pid, pid);   /* avoid a race with the child's own call and to terminate all child at a time*/ 

    job->pid = pid;
    job->start_ms = now_ms();
    job->kill_reason = 0;
    job->status = WJOB_RUNNING;

    log_worker(worker_id,
               "Job %u STARTING -> RUNNING (PID: %d).",
               job->job_id, (int)pid);

    return 0;
}

void kill_job_process(Job *job, int worker_id)
{
    if (job == NULL || job->pid <= 0)
        return;

    kill(-job->pid, SIGKILL);   /* the job's whole process group */
    kill(job->pid, SIGKILL);    /* in case setpgid() did not happen */

    log_worker(worker_id,
               "Job %u killed with SIGKILL (PID: %d).",
               job->job_id, (int)job->pid);

    
}
