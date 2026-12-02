#ifndef CLIENT_RECONNECT_H
#define CLIENT_RECONNECT_H

#include "args.h"

// Looks for the scheduler again (discovery first, then the fallback address)
// and logs in with the username the client already uses, without asking.
// Retries a few times with a pause in between. Returns the new connected
// socket, or -1 if the scheduler could not be reached.
int reconnect_scheduler(const ClientConfig *config);

#endif
