#!/usr/bin/env python3
import os, socket, struct, subprocess, sys, time

PORT, DISC = 18080, 19999
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
SCHED = os.path.join(ROOT, 'bin', 'scheduler')

MSG_EVENT = 16

def send(s, t, p=b''):
    s.sendall(struct.pack('<II', t, len(p)) + p)

def _read_n(s, n):
    buf = b''
    while len(buf) < n:
        c = s.recv(n - len(buf))
        if not c:
            return None
        buf += c
    return buf

def recv(s, timeout=2.0):
    s.settimeout(timeout)
    try:
        h = _read_n(s, 8)
        if h is None:
            return None
        t, n = struct.unpack('<II', h)
        p = _read_n(s, n) if n else b''
        if p is None:
            return None
        return t, p
    except socket.timeout:
        return None

def recv_reply(s, want, timeout=2.0):
    """Read the next message of type `want`, skipping pushed events (type 16)."""
    while True:
        m = recv(s, timeout)
        assert m is not None, "timed out waiting for type %d" % want
        if m[0] == MSG_EVENT:
            continue
        assert m[0] == want, "got type %d, wanted %d" % (m[0], want)
        return m

def conn():
    return socket.create_connection(('127.0.0.1', PORT))

def client(name='lordz'):
    s = conn()
    send(s, 1, name.encode().ljust(32, b'\0'))
    m = recv(s)
    assert m is not None and m[0] == 10, "no LOGIN_OK"
    return s

def worker(cores=4, ram=4096, gpu=0):
    s = conn()
    send(s, 100, struct.pack('<III', cores, ram, gpu))
    m = recv(s)
    assert m is not None and m[0] == 200, "no REGISTER_OK"
    return s, struct.unpack('<I', m[1])[0]

def submit(s, path='ls', cores=1, ram=100, tm=5, prio=2):
    # path[256], cores, ram, gpu, time, prio, preemptible, every, group, ndeps,
    # dep_ids[16], dep_groups[16], ndep_groups
    send(s, 2, struct.pack('<256s9I32II', path.encode(), cores, ram, 0, tm, prio,
                           0, 0, 0, 0, *([0] * 32), 0))
    t, p = recv_reply(s, 11)
    ok, jid = struct.unpack('<iI', p[:8])
    return ok, jid

def state(s, jid):
    send(s, 3, struct.pack('<I', jid))
    t, p = recv_reply(s, 12)
    return struct.unpack('<5I', p[:20])   # found, job_id, state, attempt, worker_id

def nodes(s):
    send(s, 4)
    t, p = recv_reply(s, 13)
    n = struct.unpack('<I', p[:4])[0]
    return [struct.unpack('<9I', p[4 + 36 * i:40 + 36 * i]) for i in range(n)]

def done(w, jid, final=2, diag=b''):
    send(w, 103, struct.pack('<IIiiI128s', jid, final, 0, 0, 10, diag))

def hb(w, load):
    send(w, 101, struct.pack('<III', load, 0, 0))

def assigned(w):
    """Job id of the next ASSIGN_JOB on this worker socket, or None."""
    m = recv(w, 1.0)
    return struct.unpack('<I', m[1][:4])[0] if m and m[0] == 201 else None

def run(algo, fn):
    sch = subprocess.Popen([SCHED, str(PORT), algo, '-discovery-port', str(DISC)],
                           stdout=subprocess.DEVNULL)
    time.sleep(0.5)
    try:
        fn()
        print("PASS", fn.__name__, algo)
    except Exception as e:
        print("FAIL", fn.__name__, algo, repr(e))
        raise
    finally:
        sch.terminate()
        sch.wait()
        time.sleep(0.3)

# ---------------- tests ----------------

def t_basic():
    c = client(); w, wid = worker()
    assert wid == 1001
    ok, j = submit(c); assert ok == 0 and j == 1
    assert assigned(w) == 1
    assert state(c, 1)[2] == 1                     # RUNNING
    assert nodes(c)[0][2] == 3                     # 3 of 4 cores free
    done(w, 1)
    m = recv(c); assert m is not None and m[0] == MSG_EVENT   # COMPLETED event
    time.sleep(0.3)
    assert state(c, 1)[2] == 2                     # COMPLETED
    assert nodes(c)[0][2] == 4                     # cores returned

def t_invalid():
    c = client()
    assert submit(c, prio=5)[0] == 3
    assert submit(c, cores=0)[0] == 3
    assert state(c, 999)[0] == 0                   # unknown job

def t_queue_full():
    c = client()
    for _ in range(1024):
        assert submit(c)[0] == 0
    assert submit(c)[0] == 1                       # QUEUE_FULL
    assert submit(c)[0] == 1                       # connection still alive

def t_fifo_blocks():
    c = client(); w, _ = worker(cores=2)
    submit(c, cores=4); submit(c, cores=1)
    assert assigned(w) is None                     # small job must NOT jump ahead
    assert state(c, 2)[2] == 0

def t_prio_skips():
    c = client(); w, _ = worker(cores=2)
    submit(c, cores=4); submit(c, cores=1)
    assert assigned(w) == 2

def t_priority_order():
    c = client(); w, _ = worker(cores=1)
    submit(c, cores=1, prio=3)                     # job 1 grabs the worker
    assert assigned(w) == 1
    submit(c, prio=3); submit(c, prio=1)           # job 2 (prio 3), job 3 (prio 1)
    done(w, 1)
    assert assigned(w) == 3                        # prio 1 first

def t_aging():
    c = client(); w, _ = worker(cores=1)
    submit(c); assert assigned(w) == 1             # busy the worker
    submit(c, prio=3)                              # job 2, will age
    time.sleep(11)
    submit(c, prio=2)                              # job 3, fresh
    done(w, 1)
    assert assigned(w) == 2                        # aged 3 -> 2, older wins the tie

def t_load_aware():
    c = client(); w1, _ = worker(); w2, _ = worker()
    hb(w1, 80); hb(w2, 10); time.sleep(0.3)
    submit(c)
    assert assigned(w2) == 1
    assert assigned(w1) is None

def t_worker_dies():
    c = client(); w, _ = worker()
    w.close(); time.sleep(0.5)
    assert nodes(c)[0][1] == 2                     # DEAD
    submit(c); time.sleep(0.6)
    assert state(c, 1)[2] == 0                     # stays QUEUED

def t_same_username():
    a, b = client('kg'), client('kg')
    w, _ = worker()
    submit(a)
    m = recv(a); assert m is not None and m[0] == MSG_EVENT
    assert recv(b, 0.5) is None                    # events go to the submitter only

if __name__ == '__main__':
    if not os.path.isfile(SCHED):
        sys.exit("bin/scheduler not found. Run `make scheduler` first.")
    for f in (t_basic, t_invalid, t_queue_full, t_priority_order, t_prio_skips,
              t_load_aware, t_worker_dies, t_same_username):
        run('PRIORITY', f)
    run('FIFO', t_fifo_blocks)
    if '--slow' in sys.argv:
        run('PRIORITY', t_aging)
    print("ALL PASSED")

def t_quota():
    a = client('mdot'); b = client('kaush'); w, _ = worker(cores=4)
    submit(a, cores=3); assert assigned(w) == 1      # mdot holds 75%
    submit(a, cores=2)                               # job 2 queued
    submit(b, cores=1)                               # job 3
    assert assigned(w) == 3                          # kaush runs, mdot's job waits
    assert state(a, 2)[2] == 0

def t_quota_exactly_half():
    a = client('mdot'); b = client('kaush'); w, _ = worker(cores=4)
    submit(a, cores=2); assert assigned(w) == 1      # exactly 50%: not over
    submit(a, cores=1)                               # job 2
    submit(b, cores=4)                               # job 3, cannot fit
    assert assigned(w) == 2                          # mdot's job still runs

def t_quota_nobody_else():
    a = client('mdot'); w, _ = worker(cores=4)
    submit(a, cores=3); assert assigned(w) == 1
    submit(a, cores=1)
    assert assigned(w) == 2                          # no other user waiting: unchanged

def t_cron():
    c = client(); w, _ = worker(cores=8)
    send(c, 2, struct.pack('<256s9I32II', b'ls', 1, 100, 0, 5, 2, 0, 2, 0, 0, *([0]*32), 0))
    t, p = recv_reply(c, 11)
    ok, tid = struct.unpack('<iI', p[:8]); assert ok == 0 and tid == 1
    assert assigned(w) == 1                       # first copy immediately
    time.sleep(2.3); assert assigned(w) == 2      # next after 2 s, even if job 1 still runs
    send(c, 9, struct.pack('<I', 1)); recv_reply(c, 18)   # CANCEL_CRON
    assert assigned(w) is None                    # no more copies