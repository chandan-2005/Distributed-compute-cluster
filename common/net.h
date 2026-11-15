/* net.h */
#ifndef NET_H
#define NET_H

#include <stddef.h>
#include <stdint.h>

/* UDP broadcast discovery: 2 s wait per attempt, 3 attempts.
   Returns 0 and fills ip_out/port_out on success, -1 if no reply. */
int discover_scheduler(int disc_port, char *ip_out, size_t ip_len, uint16_t *port_out);

int   tcp_listen(uint16_t port);                       /* listening fd or -1 */
int   tcp_connect(const char *ip, uint16_t port);      /* connected fd or -1 */
int   set_nonblocking(int fd);                         /* 0 ok, -1 error */
char *read_file(const char *path, size_t *size_out);   /* malloc'd, caller frees; NULL on error */

#endif