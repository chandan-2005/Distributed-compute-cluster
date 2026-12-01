#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <sys/stat.h>

#include "checkpoint.h"
#include "../common/protocol.h"
#include "../common/log.h"

//checkpoints are meant to be a few KB, anything bigger is not sent
#define MAX_CHECKPOINT_BYTES (1024 * 1024)

#ifdef __APPLE__
#define MTIME_SEC(st) ((st).st_mtimespec.tv_sec)
#define MTIME_NSEC(st) ((st).st_mtimespec.tv_nsec)
#else
#define MTIME_SEC(st) ((st).st_mtim.tv_sec)
#define MTIME_NSEC(st) ((st).st_mtim.tv_nsec)
#endif

void checkpoint_path(const Job *job, char *out, size_t size)
{
    snprintf(out, size, "%s/%s", job->job_dir, CHECKPOINT_DIR);
}

//true if st is the checkpoint we already looked at
static int already_seen(const Job *job, const struct stat *st)
{
    return job->ckpt_seen.st_ino == st->st_ino &&
           job->ckpt_seen.st_size == st->st_size &&
           MTIME_SEC(job->ckpt_seen) == MTIME_SEC(*st) &&
           MTIME_NSEC(job->ckpt_seen) == MTIME_NSEC(*st);
}

int checkpoint_restore(Job *job)
{
    if (job->ckpt_data == NULL)
        return 0;

    char dir[PATH_MAX];
    char state[PATH_MAX + 16];

    checkpoint_path(job, dir, sizeof(dir));
    snprintf(state, sizeof(state), "%s/%s", dir, CHECKPOINT_STATE);

    int fd = open(state, O_WRONLY | O_CREAT | O_TRUNC, 0600);

    if (fd < 0)
        return -1;

    size_t done = 0;

    while (done < job->ckpt_size) {
        ssize_t w = write(fd, job->ckpt_data + done, job->ckpt_size - done);

        if (w < 0 && errno == EINTR)
            continue;

        if (w < 0) {
            int saved = errno;
            close(fd);
            errno = saved;
            return -1;
        }

        done += (size_t)w;
    }

    //this is the checkpoint the scheduler already has, do not send it back
    fstat(fd, &job->ckpt_seen);
    close(fd);

    free(job->ckpt_data);
    job->ckpt_data = NULL;
    return 0;
}

int check_checkpoint(WorkerState *worker, Job *job)
{
    char dir[PATH_MAX];
    char state[PATH_MAX + 16];

    checkpoint_path(job, dir, sizeof(dir));
    snprintf(state, sizeof(state), "%s/%s", dir, CHECKPOINT_STATE);

    int fd = open(state, O_RDONLY);

    if (fd < 0)
        return 0;   //nothing saved yet

    struct stat st;

    //a job saves by renaming a new file over "state", which changes the
    //inode, so a change is noticed even within the same second
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) ||
        already_seen(job, &st)) {
        close(fd);
        return 0;
    }

    job->ckpt_seen = st;

    if (st.st_size > MAX_CHECKPOINT_BYTES) {
        log_worker(worker->worker_id,
                   "Job %u: checkpoint is too large (%lld bytes), "
                   "not sent.", job->job_id, (long long)st.st_size);
        close(fd);
        return 0;
    }

    size_t size = (size_t)st.st_size;
    unsigned char *data = malloc(size > 0 ? size : 1);
    size_t got = 0;

    while (data != NULL && got < size) {
        ssize_t r = read(fd, data + got, size - got);

        if (r <= 0)
            break;

        got += (size_t)r;
    }

    close(fd);

    if (data == NULL || got != size) {
        free(data);
        return 0;   //it changes again soon, try at the next check
    }

    ckpt_hdr_t hdr;

    hdr.job_id = job->job_id;
    hdr.number = job->ckpt_number + 1;
    hdr.size = (uint32_t)size;

    int rc = send_msg2(worker->scheduler_fd, MSG_W_CHECKPOINT,
                       &hdr, sizeof(hdr), data, (uint32_t)size);
    free(data);

    if (rc < 0)
        return -1;

    job->ckpt_number = hdr.number;

    log_worker(worker->worker_id,
               "Job %u checkpoint #%u sent (%zu bytes).",
               job->job_id, hdr.number, size);

    return 0;
}
