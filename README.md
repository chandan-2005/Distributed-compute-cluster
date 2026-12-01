# Distributed Compute Cluster

Scheduler, worker and client for the OSN course project (deadline 2 Dec 2026).

## Build and run
```
make                      # builds ./scheduler ./worker ./client
make scheduler            # build one part only
make clean

./scheduler 8080 PRIORITY [-discovery-port 9999]
sudo ./worker [<ip> <port>] -cores 4 -ram 2048 [-gpu 1] [-discovery-port 9999]
./client [<ip> <port>] [-user name] [-discovery-port 9999]
```
The worker needs sudo for privilege dropping; without it, it warns and runs jobs as the current user.

## Worker environment variables

| Variable | Meaning |
|---|---|
| OSN_CACHE_DIR | Folder for the executable cache (default `cache`). Give each worker on one machine its own folder. |
| OSN_CACHE_SIZE_MB | Size limit of that folder in MB (default 512). The least recently used programs are deleted first. |
| OSN_CHECKPOINT_DIR | Set by the worker for every job: a folder where the job saves its progress as `state`. Write a temporary file and `rename()` it, so a half-written checkpoint is never read. |

## Layout
| Path | Owner | Contents |
|---|---|---|
| common/proto.h, proto.c | shared | wire protocol, framing, parse_msg |
| common/common.h, common.c | shared | log_line, now_ms, state strings, username check |
| common/net.h, net.c | shared | UDP discovery, TCP helpers, read_file |
| scheduler/ | (name) | queue, scheduling pass, workers, clients |
| worker/ | (name) | fork/exec, limits, telemetry, heartbeats |
| client/ | (name) | prompt, commands, event display |
| tests/ | all | test programs (infinite_loop, mem_leak, ...) |

## Protocol rules
1. Every message is `[msg_hdr_t {type, len}][payload]`, using `send_msg` / `send_msg2`.
2. Variable-size data follows a fixed struct in the same message (see comments in proto.h).
3. Receivers validate `len` against the expected struct size before reading.
4. Never put pointers or `int`/`long` in wire structs. Use fixed-width types.
5. Any change to proto.h: tell the team in the group chat first. It breaks everyone's build.
6. Call `signal(SIGPIPE, SIG_IGN)` in every `main()`.

## Message to payload
| Message | Payload |
|---|---|
| MSG_LOGIN | login_req_t |
| MSG_LOGIN_OK | none |
| MSG_SUBMIT / MSG_SUBMIT_REPLY | submit_req_t / submit_reply_t (ok = SUBMIT_* code) |
| MSG_STATUS, MSG_CANCEL, MSG_MIGRATE, MSG_CANCEL_CRON | id_req_t |
| MSG_LOGS | logs_req_t |
| MSG_NODES_REPLY | nodes_reply_t + node_info_t[] |
| MSG_CRONS_REPLY | crons_reply_t + cron_info_t[] |
| MSG_STATUS_REPLY | status_reply_t |
| MSG_EVENT | event_t |
| MSG_LOG_DATA, MSG_W_OUTPUT | output_chunk_t + bytes |
| MSG_LOG_END | id_req_t |
| MSG_SIMPLE_REPLY, MSG_ERROR | simple_reply_t |
| MSG_W_REGISTER / MSG_S_REGISTER_OK | register_req_t / register_ok_t |
| MSG_W_HEARTBEAT | heartbeat_t + job_telemetry_t[] |
| MSG_W_JOB_DONE | job_done_t |
| MSG_W_CACHE_REPORT | cache_report_t + sha[] (SHA_FIELD_LEN each) |
| MSG_W_NEED_BINARY, MSG_S_BINARY_CACHED | sha_ref_t |
| MSG_W_CHECKPOINT, MSG_S_CHECKPOINT | ckpt_hdr_t + bytes |
| MSG_S_ASSIGN_JOB | assign_job_t |
| MSG_S_BINARY | binary_hdr_t + bytes |
| MSG_S_KILL_JOB, MSG_S_MIGRATE_JOB | kill_job_t |