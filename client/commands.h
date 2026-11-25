#ifndef CLIENT_COMMANDS_H
#define CLIENT_COMMANDS_H

#include <stdint.h>

#include "session.h"

// Command handlers. args is the rest of the line after the command word
// (NULL if there was nothing). Each one returns 1 if it sent a request and
// a reply is now expected, 0 if it finished on its own.
int cmd_nodes(Session *session, char *args);
int cmd_submit(Session *session, char *args);
int cmd_status(Session *session, char *args);

// Reply printers, called with the payload of the matching message.
void show_nodes_reply(const void *payload, uint32_t len);
void show_submit_reply(const void *payload, uint32_t len);
void show_status_reply(const void *payload, uint32_t len);

// MSG_ERROR and MSG_SIMPLE_REPLY both carry one line of text.
void show_simple_reply(const void *payload, uint32_t len);

#endif
