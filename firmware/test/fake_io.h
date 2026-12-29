#ifndef FAKE_IO_H
#define FAKE_IO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Simulated serial port behind io.h. Input is a queue the test fills.
 * When the queue is empty, io_getc returns -1, except that after `limit`
 * empty reads in a row it returns ESC (0x1B) once, so loops waiting for a
 * key always end. Output collects into one string. */
void fake_io_reset(void);              /* empty queue and output, limit 1000 */
void fake_io_push(const char *s);
void fake_io_set_idle_limit(int limit);
void fake_io_set_connected(bool connected); /* default true; reset by fake_io_reset */
const char *fake_io_output(void);
size_t fake_io_output_len(void); /* output may hold raw bytes */
void fake_io_clear_output(void);

/* Times (fake_now) of each io_getc call since reset, up to 4096. */
int fake_io_poll_count(void);
uint64_t fake_io_poll_time(int i);

#endif
