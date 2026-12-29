#ifndef IO_H
#define IO_H

#include <stdbool.h>
#include <stddef.h>

int io_getc(void);            /* next received character, or -1 if none */
void io_write(const char *s); /* send a string */
void io_write_raw(const void *data, size_t n); /* bytes, unchanged */
bool io_connected(void);      /* a terminal is attached (USB serial open) */

#endif
