#ifndef CLIENT_SESSION_H
#define CLIENT_SESSION_H

#include <stddef.h>
#include <stdint.h>

#include "common/protocol.h"

typedef struct {
    int fd;
    char *inbuf;
    size_t in_len;
    size_t in_cap;
} Session;

void session_init(Session *s, int fd);

// closes the socket and frees the receive buffer, fd becomes -1
void session_close(Session *s);

// Reads whatever the socket has right now into the receive buffer.
// Meant to be called after poll() reported POLLIN, and never blocks.
// Returns 0 on success (including "nothing to read"), -1 if the scheduler
// closed the connection or the read failed.
int session_fill(Session *s);

// Takes the next complete message out of the buffer. Returns 1 and sets
// *payload to a malloc'd copy (NULL when len is 0, caller frees), 0 if no
// complete message is buffered yet, -1 if the stream is corrupt.
int session_next(Session *s, msg_hdr_t *hdr, void **payload);

int session_send(Session *s, uint32_t type, const void *payload, uint32_t len);

#endif
