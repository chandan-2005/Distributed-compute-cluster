#ifndef CLIENT_CONNECT_H
#define CLIENT_CONNECT_H

#include "args.h"

// Finds the scheduler (UDP discovery first, command-line fallback second)
// and connects over TCP. Returns the connected socket, or -1 on failure.
int connect_scheduler(const ClientConfig *config);

#endif
