#ifndef CLIENT_COMMANDS_H
#define CLIENT_COMMANDS_H

#include <stdint.h>

#include "session.h"

// Command handlers. args is the rest of the line after the command word
// (NULL if there was nothing). Each one returns 1 if it sent a request and
// a reply is now expected, 0 if it finished on its own.
int cmd_nodes(Session *session, char *args);
int cmd_cancel(Session *session, char *args);
int cmd_migrate(Session *session, char *args);
int cmd_submit(Session *session, char *args);
int cmd_status(Session *session, char *args);
int cmd_logs(Session *session, char *args);
int cmd_crons(Session *session, char *args);
int cmd_cancel_cron(Session *session, char *args);

// Reads a job id from one token of a command line. Returns 0 on success,
// -1 if the text is missing or is not a positive whole number.
int parse_job_id(const char *text, uint32_t *id);

// Reply printers, called with the payload of the matching message.
void show_nodes_reply(const void *payload, uint32_t len);
void show_submit_reply(const void *payload, uint32_t len);
void show_status_reply(const void *payload, uint32_t len);
void show_crons_reply(const void *payload, uint32_t len);

// MSG_LOG_DATA carries a piece of job output, MSG_LOG_END closes the request.
// show_log_end returns 1 if it closed an open request, 0 for a stale message.
void show_log_data(const void *payload, uint32_t len);
int show_log_end(const void *payload, uint32_t len);

// If output stopped in the middle of a line, ends that line so something
// else can be printed. Returns 1 if it printed a newline.
int logs_end_partial_line(void);

// 1 while logs -f is running, which has no reply deadline.
int logs_following(void);

// Forgets the open logs request, so late data for it is ignored.
void logs_abort(void);

// Called on Ctrl+C: if logs -f is running, tells the scheduler to stop
// streaming, then forgets the request.
void logs_interrupt(Session *session);

// MSG_ERROR and MSG_SIMPLE_REPLY both carry one line of text.
void show_simple_reply(const void *payload, uint32_t len);

#endif
