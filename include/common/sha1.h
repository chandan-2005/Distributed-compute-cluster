
#ifndef SHA1_H
#define SHA1_H
#include <stddef.h>
void sha1_hex(const void *data, size_t n, char out[41]);   /* 40 hex chars + NUL */
#endif