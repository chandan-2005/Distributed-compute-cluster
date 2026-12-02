#ifndef CLIENT_LOOP_H
#define CLIENT_LOOP_H

#include "args.h"
#include "session.h"

#define LOOP_QUIT 0
#define LOOP_LOST 1

// Runs the interactive prompt. Watches stdin and the scheduler socket
// together, so [Event] lines show up even while the user is idle at the
// prompt. Returns LOOP_QUIT when the user quits, LOOP_LOST if the connection
// was lost (the caller can reconnect and call it again).
int loop_run(Session *session, ClientConfig *config);

#endif
