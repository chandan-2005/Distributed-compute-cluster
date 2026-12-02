#ifndef CLIENT_DEPS_H
#define CLIENT_DEPS_H

#include <stddef.h>

#include "common/protocol.h"

// Reads the value of -depends-on: job ids and g<group id> separated by
// commas, for example 1,2,g3. Fills the dependency fields of req.
// Returns 0 on success, -1 after printing a message.
int parse_depends(const char *list, submit_req_t *req);

// Writes a short description of what req waits on, like "Job 1, Group 3".
void describe_depends(const submit_req_t *req, char *out, size_t size);

#endif
