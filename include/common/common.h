/* common.h */
#ifndef COMMON_H
#define COMMON_H

#include <stddef.h>
#include "common/protocol.h"

void        log_line(const char *tag, const char *fmt, ...);
long long   now_ms(void);

const char *job_state_str(job_state_t s);
const char *worker_state_str(worker_state_t s);
int         valid_username(const char *name);          /* 1 = ok */
void        safe_strcpy(char *dst, size_t dst_size, const char *src);

#endif