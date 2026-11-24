#ifndef CLIENT_LOGIN_H
#define CLIENT_LOGIN_H

#include "args.h"

// Asks for a username (unless -user was given), logs in on fd and stores
// the accepted name in config->username. Returns 0 on success, -1 on failure.
int client_login(int fd, ClientConfig *config);

// Sends MSG_LOGIN with an already known name and waits for the scheduler's
// answer. No prompt and no output on success. Returns 0 or -1.
int login_send(int fd, const char *username);

#endif
