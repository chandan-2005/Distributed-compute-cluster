# Distributed Compute Cluster

A small job-scheduling cluster written in C for the OSN course project. A **scheduler** accepts jobs from **clients**, picks a **worker** for each one, sends the program to that worker, and reports what happened. Workers run the jobs under CPU, memory and time limits.

```
 client  ──TCP──►  scheduler  ──TCP──►  worker(s)
                      ▲                    │
                      └── heartbeats, output, results
 (UDP broadcast lets clients and workers find the scheduler without an IP)
```

## Build

Needs `gcc`, `make` and a POSIX system (Linux or macOS).

```
make              # builds ./scheduler ./worker ./client in the repo root
make scheduler    # build one part only (also: worker, client)
make clean
```

The executables are written to the repo root. Sources are in `src/<scheduler|worker|client|common>/` and headers in `include/<...>/`.

## Run

Start the scheduler first, then one or more workers, then a client.

### Scheduler
```
./scheduler <port> <FIFO|PRIORITY> [-discovery-port <port>]
./scheduler 8080 PRIORITY
```
- `<port>`: TCP port that workers and clients connect to.
- `FIFO` runs jobs in arrival order. `PRIORITY` runs the lowest `-prio` number first.
- `-discovery-port`: UDP port used for discovery. Default 9999.

The scheduler reads the program of each job from **its own disk**, using the path given to `submit`. Start it from the folder the paths are relative to (normally the repo root).

### Worker
```
sudo ./worker [<scheduler_ip> <scheduler_port>] -cores <n> -ram <MB> [-gpu <n>] [-discovery-port <port>]
sudo ./worker 192.168.1.10 8080 -cores 4 -ram 2048
```
- `<scheduler_ip> <scheduler_port>`: where the scheduler is. If left out, the worker looks for it by UDP broadcast.
- `-cores`, `-ram` (MB): what this worker offers. Values above the real machine are lowered to the real values with a warning.
- `-gpu`: number of GPUs to advertise (a counter only).
- `-discovery-port`: must match the scheduler's. Default 9999.

The worker needs `sudo` so it can run jobs as the unprivileged user `nobody`. Without it, it warns and runs jobs as the current user.

### Client
```
./client [<scheduler_ip> <scheduler_port>] [-user <name>] [-discovery-port <port>]
./client 192.168.1.10 8080 -user alice
```
- `-user`: 1 to 31 letters, digits, `_`, `-` or `.`. If left out, the client asks for a name.
- Without an IP and port, the client finds the scheduler by UDP broadcast.

## Client commands

Type these at the `client>` prompt.

| Command | What it does |
|---|---|
| `help` | List the commands |
| `nodes` | Show every worker, its state and its free resources |
| `submit <binary> <flags>` | Submit a job (flags below) |
| `status <job_id>` | Show a job's state, worker and resource use |
| `logs <job_id> [-f]` | Print a job's output. `-f` keeps following it while it runs |
| `cancel <job_id>` | Cancel a queued, waiting or running job |
| `migrate <job_id>` | Move a running job to another worker |
| `crons` | List the recurring job templates |
| `cancel-cron <cron_id>` | Stop a recurring template from creating more jobs |
| `exit` / `quit` / Ctrl+D | Leave the client |

Job progress is printed as events, for example `[Event] Job 3 RUNNING on Worker 1001.`, `COMPLETED successfully.` or `FAILED. Reason: ...`.

### `submit` flags

```
submit <binary> -cores <n> -ram <MB> -time <sec> -prio <1-3> [-gpu <n>]
       [-depends-on <ids>] [-group <id>] [-preemptible] [-every <sec>]
```

| Flag | Required | Meaning |
|---|---|---|
| `-cores <n>` | yes | CPU cores the job needs |
| `-ram <MB>` | yes | Memory limit of the job |
| `-time <sec>` | yes | Wall-clock limit. The job is killed when it runs longer |
| `-prio <1-3>` | yes | Priority. 1 is the most urgent |
| `-gpu <n>` | no | GPUs the job needs (default 0) |
| `-group <id>` | no | Put the job in a group so others can depend on the whole group |
| `-depends-on <ids>` | no | Wait until these jobs finish successfully. Comma-separated job ids and groups, for example `1,2,g3` |
| `-preemptible` | no | Allow the scheduler to stop this job to make room for a priority 1 job |
| `-every <sec>` | no | Repeat the job every N seconds. Cannot be combined with `-depends-on` |

`<binary>` is a path the **scheduler** can read, for example `./sample_test/hello`.

Example:
```
client> submit ./sample_test/hello -cores 1 -ram 50 -time 10 -prio 2
client> status 1
client> logs 1
```

## Environment variables (worker)

| Variable | Meaning |
|---|---|
| `OSN_CACHE_DIR` | Folder where the worker keeps programs it has received (default `cache`). Give every worker on the same machine its own folder. |
| `OSN_CACHE_SIZE_MB` | Size limit of that folder in MB (default 512). The least recently used programs are deleted first. |
| `OSN_CHECKPOINT_DIR` | Set by the worker for every job. It is a folder where the job can save its progress in a file named `state`. Write a temporary file and `rename()` it, so a half-written checkpoint is never read. |

Example with two workers on one machine:
```
sudo OSN_CACHE_DIR=/tmp/cache1 ./worker 127.0.0.1 8080 -cores 2 -ram 1024
sudo OSN_CACHE_DIR=/tmp/cache2 ./worker 127.0.0.1 8080 -cores 2 -ram 1024
```

## How jobs run

- The client sends only the program's path. The scheduler reads the file and sends it to the chosen worker.
- The worker stores it in the cache (named by its SHA-1), checks it again before every run, and fetches it again if the copy is damaged.
- Each job runs as `nobody` in its own process group, with CPU, memory and process-count limits, plus the wall-clock limit from `-time`. Output goes to `/tmp/osn_job_<id>/output.log` on the worker and is streamed to the scheduler, which `logs` reads.
- Workers send a heartbeat every 2 seconds. A worker that goes quiet is marked suspected after about 2 seconds and dead after about 6, and its jobs are run again on another worker. A worker that reconnects gets a new id.
- A job that is stopped by a limit fails with a reason, for example `Wall-clock timeout exceeded`, `Memory limit exceeded (N MB limit)`, `Resources exceeded (too many processes, limit 64)`, `Exited with code N` or a signal name. The memory and process-count reasons are detected on Linux only.
- Jobs that write checkpoints to `OSN_CHECKPOINT_DIR` continue from the last checkpoint after a `migrate`, a preemption or a worker failure.

## Running it on several machines

- Workers and the client must be able to reach the scheduler's IP and port. UDP broadcast discovery only works inside one network, so on anything else pass the IP and port explicitly.
- Run the scheduler and the client on the same machine, or make sure the paths given to `submit` exist on the scheduler's machine.
- WSL2 sits behind NAT: other machines cannot reach a worker inside it, and broadcast does not cross it. Pass the scheduler's IP explicitly and check that the worker can reach the scheduler's port (`nc -vz <ip> <port>`).
- Programs sent to a worker must be built for that worker's operating system and CPU type.

## Testing

The course's sample programs are in `sample_test/` (build them with `make` inside that folder). To submit all of them to the connected workers and check every result:

```
./scheduler 8080 PRIORITY                              # terminal 1
sudo OSN_CACHE_DIR=/tmp/c1 ./worker 127.0.0.1 8080 -cores 2 -ram 1024   # terminal 2
sudo OSN_CACHE_DIR=/tmp/c2 ./worker 127.0.0.1 8080 -cores 2 -ram 1024   # terminal 3
./run_samples.sh -s 127.0.0.1 -p 8080                  # terminal 4, from the repo root
```

The script prints a table of expected against actual results and exits with the number of failed checks. Options: `--full` (let `counter` finish its 60 seconds) and `--skip-bombs` (leave out `leak` and `forkbomb`). See `sample_test/TEST.md` for the manual test scenarios.

## Layout

| Path | Contents |
|---|---|
| `src/common`, `include/common` | Wire protocol, framing, logging, UDP discovery, TCP helpers, SHA-1 |
| `src/scheduler`, `include/scheduler` | Job queue, scheduling pass, dependencies, preemption, quotas, recurring jobs, worker and client handling |
| `src/worker`, `include/worker` | Argument parsing, job execution and limits, cache, checkpoints, heartbeats |
| `src/client`, `include/client` | Prompt, commands, login, event display |
| `sample_test/` | The course's sample programs and test scenarios |
| `Makefile` | Builds `./scheduler`, `./worker` and `./client` |

## Protocol rules

1. Every message is `[msg_hdr_t {type, len}][payload]`, sent with `send_msg`.
2. Variable-size data follows a fixed struct in the same message (see the comments in `include/common/protocol.h`).
3. Receivers check `len` against the expected struct size before reading.
4. Never put pointers or `int`/`long` in wire structs. Use fixed-width types.
5. Any change to `protocol.h` breaks everyone's build, so tell the team first.
6. Call `signal(SIGPIPE, SIG_IGN)` in every `main()`.