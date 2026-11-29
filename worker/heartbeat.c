#include <stdint.h>
#include <string.h>
#include <errno.h>

#include "worker.h"
#include "telemetry.h"
#include "../common/common.h"
#include "../common/log.h"
#include "../common/protocol.h"

/*
 * MSG_W_HEARTBEAT = heartbeat_t, then n_jobs x job_telemetry_t.
 *
 * Carries the CPU load (used by load-aware scheduling, 4D), the number
 * of running jobs, and live numbers for every RUNNING job (5D).  The
 * worker keeps sending heartbeats while DRAINING; the scheduler decides
 * liveness from them (4C).
 */
void send_heartbeat(WorkerState *worker)
{
    if (worker == NULL || worker->scheduler_fd < 0)
        return;

    job_telemetry_t entries[MAX_TELEMETRY];
    uint32_t count = 0;
    uint32_t running = 0;

    for (Job *job = worker->jobs; job != NULL; job = job->next) {
        if (job->status != WJOB_RUNNING)
            continue;

        running++;

        /* Fresh numbers; on failure the previous ones are kept. */
        update_job_telemetry(job);

        if (count < MAX_TELEMETRY) {
            entries[count].job_id      = job->job_id;
            entries[count].ram_mb      = job->cur_ram_mb;
            entries[count].page_faults = job->page_faults;
            entries[count].cpu_time_ms = job->cpu_time_ms;
            count++;
        }
    }

    heartbeat_t beat;

    memset(&beat, 0, sizeof(beat));

    beat.cpu_load_pct = get_cpu_load_pct();
    beat.running_jobs = running;
    beat.n_jobs       = count;

    /* Restart the timer first so a failing send is not retried in a
     * tight loop; the event loop notices a dead socket on its own. */
    worker->last_heartbeat_ms = now_ms();

    if (send_msg2(worker->scheduler_fd, MSG_W_HEARTBEAT,
                  &beat, sizeof(beat),
                  entries, count * (uint32_t)sizeof(job_telemetry_t)) < 0)
    {
        log_worker(worker->worker_id,
                   "Could not send heartbeat: %s.", strerror(errno));
    }
}

/* Call on every event-loop iteration (poll timeout <= ~500 ms). */
void maybe_send_heartbeat(WorkerState *worker)
{
    if (worker == NULL)
        return;

    long long now = now_ms();

    if (worker->last_heartbeat_ms == 0 ||
        now - worker->last_heartbeat_ms >=
            (long long)HEARTBEAT_INTERVAL_SEC * 1000LL)
        send_heartbeat(worker);
}

/*
 * poll() timeout for the event loop: the usual tick, shortened so the
 * loop wakes exactly when the next heartbeat is due.  Without this the
 * 500 ms tick would stretch the 2 s interval to up to 2.5 s, which the
 * scheduler could mistake for a missed heartbeat (4C).
 */
int heartbeat_wait_ms(const WorkerState *worker, int max_ms)
{
    if (worker == NULL || worker->last_heartbeat_ms == 0)
        return 0;

    long long due = worker->last_heartbeat_ms +
                    (long long)HEARTBEAT_INTERVAL_SEC * 1000LL - now_ms();

    if (due < 0)
        due = 0;

    return due < max_ms ? (int)due : max_ms;
}
