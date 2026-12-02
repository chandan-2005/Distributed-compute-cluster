#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <strings.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/time.h>

#include "cache.h"
#include "../common/log.h"
#include "../common/sha1.h"

#define DEFAULT_CACHE_DIR "cache"
#define SHA_HEX_LEN 40
#define TMP_SUFFIX ".tmp"
#define DEFAULT_CACHE_MB 512

#ifdef __APPLE__
#define MTIME_SEC(st) ((st).st_mtimespec.tv_sec)
#define MTIME_NSEC(st) ((st).st_mtimespec.tv_nsec)
#else
#define MTIME_SEC(st) ((st).st_mtim.tv_sec)
#define MTIME_NSEC(st) ((st).st_mtim.tv_nsec)
#endif

static char cache_dir[PATH_MAX];
static long long cache_limit_bytes;

static int valid_sha(const char *sha)
{
    if (strlen(sha) != SHA_HEX_LEN)
        return 0;

    for (int i = 0; i < SHA_HEX_LEN; i++) {
        if (!isxdigit((unsigned char)sha[i]))
            return 0;
    }

    return 1;
}

//true if an entry name looks like <file name>.<sha1>
static int entry_has_sha(const char *entry, const char *sha)
{
    size_t len = strlen(entry);

    if (len <= SHA_HEX_LEN + 1)
        return 0;

    if (entry[len - SHA_HEX_LEN - 1] != '.')
        return 0;

    return strcmp(entry + len - SHA_HEX_LEN, sha) == 0;
}

int cache_init(void)
{
    const char *dir = getenv("OSN_CACHE_DIR");

    if (dir == NULL || dir[0] == '\0')
        dir = DEFAULT_CACHE_DIR;

    if (mkdir(dir, 0755) < 0 && errno != EEXIST) {
        log_worker(-1, "Could not create cache folder %s: %s.",
                   dir, strerror(errno));
        return -1;
    }

    long long mb = DEFAULT_CACHE_MB;
    const char *size = getenv("OSN_CACHE_SIZE_MB");

    if (size != NULL && atoll(size) > 0)
        mb = atoll(size);

    cache_limit_bytes = mb * 1024 * 1024;

    //an absolute path keeps working even if the working directory changes
    if (realpath(dir, cache_dir) == NULL)
        snprintf(cache_dir, sizeof(cache_dir), "%s", dir);

    return 0;
}

int cache_store(const char *name, const char *sha,
                const void *data, size_t size)
{
    if (cache_dir[0] == '\0' || !valid_sha(sha) || name[0] == '\0') {
        errno = EINVAL;
        return -1;
    }

    char path[PATH_MAX];
    char tmp[PATH_MAX];

    int n = snprintf(path, sizeof(path), "%s/%s.%s", cache_dir, name, sha);

    if (n < 0 || (size_t)n >= sizeof(path) - sizeof(TMP_SUFFIX)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    memcpy(tmp, path, (size_t)n);
    memcpy(tmp + n, TMP_SUFFIX, sizeof(TMP_SUFFIX));

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0755);

    if (fd < 0)
        return -1;

    const unsigned char *bytes = data;
    size_t written = 0;

    while (written < size) {
        ssize_t w = write(fd, bytes + written, size - written);

        if (w < 0) {
            if (errno == EINTR)
                continue;

            int saved = errno;
            close(fd);
            unlink(tmp);
            errno = saved;
            return -1;
        }

        written += (size_t)w;
    }

    fchmod(fd, 0755);
    close(fd);

    //rename so nobody ever sees a half-written program
    if (rename(tmp, path) < 0) {
        int saved = errno;
        unlink(tmp);
        errno = saved;
        return -1;
    }

    return 0;
}

int cache_find(const char *sha, char *path, size_t size)
{
    if (cache_dir[0] == '\0' || !valid_sha(sha))
        return -1;

    DIR *dir = opendir(cache_dir);

    if (dir == NULL)
        return -1;

    int found = -1;
    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL) {
        if (!entry_has_sha(entry->d_name, sha))
            continue;

        int n = snprintf(path, size, "%s/%s", cache_dir, entry->d_name);

        if (n > 0 && (size_t)n < size)
            found = 0;

        break;
    }

    closedir(dir);
    return found;
}

int cache_verify(const char *path, const char *sha)
{
    struct stat st;
    int fd = open(path, O_RDONLY);

    if (fd < 0)
        return -1;

    if (fstat(fd, &st) < 0 || st.st_size < 0) {
        close(fd);
        return -1;
    }

    char *data = malloc((size_t)st.st_size + 1);
    size_t got = 0;

    while (data != NULL && got < (size_t)st.st_size) {
        ssize_t r = read(fd, data + got, (size_t)st.st_size - got);

        if (r < 0 && errno == EINTR)
            continue;

        if (r <= 0)
            break;

        got += (size_t)r;
    }

    close(fd);

    char hex[41];
    int ok = data != NULL && got == (size_t)st.st_size;

    if (ok) {
        sha1_hex(data, got, hex);
        ok = strncasecmp(hex, sha, SHA_HEX_LEN) == 0;
    }

    free(data);
    return ok ? 0 : -1;
}

int cache_copy(const char *src, const char *dest)
{
    int in = open(src, O_RDONLY);

    if (in < 0)
        return -1;

    int out = open(dest, O_WRONLY | O_CREAT | O_EXCL, 0755);

    if (out < 0) {
        int saved = errno;
        close(in);
        errno = saved;
        return -1;
    }

    char buf[65536];
    int rc = 0;

    for (;;) {
        ssize_t r = read(in, buf, sizeof(buf));

        if (r < 0 && errno == EINTR)
            continue;

        if (r <= 0) {
            rc = (r < 0) ? -1 : 0;
            break;
        }

        ssize_t sent = 0;

        while (sent < r) {
            ssize_t w = write(out, buf + sent, (size_t)(r - sent));

            if (w < 0 && errno == EINTR)
                continue;

            if (w < 0) {
                rc = -1;
                break;
            }

            sent += w;
        }

        if (rc < 0)
            break;
    }

    int saved = errno;

    fchmod(out, 0755);
    close(in);
    close(out);

    if (rc < 0) {
        unlink(dest);
        errno = saved;
        return -1;
    }

    //starting a job from this program counts as using it
    utimes(src, NULL);

    return 0;
}

//true if a job on this worker needs the program with this hash
static int in_use(const WorkerState *worker, const char *sha)
{
    for (const Job *job = worker->jobs; job != NULL; job = job->next) {
        if (job->is_file && strcmp(job->sha, sha) == 0)
            return 1;
    }

    return 0;
}

int cache_evict(const WorkerState *worker, const char *keep_sha)
{
    int evicted = 0;

    for (;;) {
        DIR *dir = opendir(cache_dir);

        if (dir == NULL)
            return evicted;

        long long total = 0;
        char oldest[PATH_MAX] = "";
        long long oldest_size = 0;
        struct timespec oldest_time = { 0, 0 };
        struct dirent *entry;

        while ((entry = readdir(dir)) != NULL) {
            size_t len = strlen(entry->d_name);

            if (len <= SHA_HEX_LEN + 1 ||
                entry->d_name[len - SHA_HEX_LEN - 1] != '.')
                continue;

            const char *sha = entry->d_name + len - SHA_HEX_LEN;
            char path[PATH_MAX];
            struct stat st;

            int n = snprintf(path, sizeof(path), "%s/%s",
                             cache_dir, entry->d_name);

            if (n < 0 || (size_t)n >= sizeof(path) ||
                !valid_sha(sha) || stat(path, &st) < 0)
                continue;

            total += st.st_size;

            if (strcmp(sha, keep_sha) == 0 || in_use(worker, sha))
                continue;

            struct timespec used = { MTIME_SEC(st), MTIME_NSEC(st) };

            if (oldest[0] == '\0' ||
                used.tv_sec < oldest_time.tv_sec ||
                (used.tv_sec == oldest_time.tv_sec &&
                 used.tv_nsec < oldest_time.tv_nsec)) {
                snprintf(oldest, sizeof(oldest), "%s", path);
                oldest_size = st.st_size;
                oldest_time = used;
            }
        }

        closedir(dir);

        //fits already, or everything left is protected
        if (total <= cache_limit_bytes || oldest[0] == '\0')
            return evicted;

        if (unlink(oldest) < 0)
            return evicted;

        log_worker(worker->worker_id,
                   "Cache over its limit, evicted %s (%lld bytes).",
                   strrchr(oldest, '/') + 1, oldest_size);

        evicted++;
    }
}

int cache_list(char (*out)[SHA_FIELD_LEN], int max)
{
    if (cache_dir[0] == '\0')
        return 0;

    DIR *dir = opendir(cache_dir);

    if (dir == NULL)
        return 0;

    int count = 0;
    struct dirent *entry;

    while (count < max && (entry = readdir(dir)) != NULL) {
        size_t len = strlen(entry->d_name);

        if (len <= SHA_HEX_LEN + 1)
            continue;

        const char *sha = entry->d_name + len - SHA_HEX_LEN;

        if (sha[-1] != '.')
            continue;

        char hash[SHA_FIELD_LEN];

        memset(hash, 0, sizeof(hash));
        memcpy(hash, sha, SHA_HEX_LEN);

        //leftover .tmp files and strangers in the folder are skipped
        if (!valid_sha(hash))
            continue;

        memcpy(out[count], hash, SHA_FIELD_LEN);
        count++;
    }

    closedir(dir);
    return count;
}

int cache_send_report(WorkerState *worker)
{
    //the scheduler refuses reports longer than its own table
    enum { MAX_REPORT = 128 };

    static char hashes[MAX_REPORT][SHA_FIELD_LEN];

    cache_report_t report;

    memset(&report, 0, sizeof(report));
    report.count = (uint32_t)cache_list(hashes, MAX_REPORT);

    log_worker(worker->worker_id, "Cache holds %u program(s).",
               report.count);

    return send_msg2(worker->scheduler_fd, MSG_W_CACHE_REPORT,
                     &report, sizeof(report),
                     hashes, report.count * SHA_FIELD_LEN);
}
