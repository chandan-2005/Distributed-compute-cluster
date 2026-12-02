#ifndef SCHED_CONN_H
#define SCHED_CONN_H

#include "state.h"

extern conn_t conns[MAX_CONNS];
extern worker_t workers[MAX_WORKERS];
extern int nworkers;

void conn_init(void);
int  conn_accept(int listen_fd);                 /* returns slot or -1 */
void conn_close(int idx, const char *why);
int  conn_queue(int idx, uint32_t type, const void *a, uint32_t alen,
                const void *b, uint32_t blen);   /* append to outbuf */
void conn_on_readable(int idx);
void conn_on_writable(int idx);

#endif