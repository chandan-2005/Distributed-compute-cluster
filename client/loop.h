#ifndef CLIENT_LOOP_H
#define CLIENT_LOOP_H

#include "args.h"
#include "session.h"

// Runs the interactive prompt. Watches stdin and the scheduler socket
// together, so [Event] lines show up even while the user is idle at the
// prompt. Returns 0 when the user quits, 1 if the connection was lost.
int loop_run(Session *session, ClientConfig *config);

#endif
