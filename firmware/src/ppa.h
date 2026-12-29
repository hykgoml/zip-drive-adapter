#ifndef PPA_H
#define PPA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Iomega PPA (Zip 100 parallel) in nibble mode. Written from the protocol as
 * used by Linux drivers/scsi/ppa.c. No printing; no knowledge of commands.
 *
 * Every function needs all three buffers on and the data direction out, and
 * leaves the drive disconnected. */

typedef enum {
    PPA_OK,
    PPA_NOT_FOUND, /* no PPA chip answered */
    PPA_NO_TARGET, /* nothing at this SCSI ID */
    PPA_TIMEOUT,
    PPA_BAD_PHASE,
    PPA_OVERRUN,   /* more data than the buffer holds */
    PPA_CANCELLED,
    PPA_REFUSED,   /* not on the driver's list of allowed commands; nothing was sent */
    PPA_FAULT,     /* the bus layer faulted; see bus_fault_reason */
} ppa_err_t;

typedef bool (*ppa_cancel_fn)(void);   /* polled at least every 10 ms while waiting */
void ppa_set_cancel(ppa_cancel_fn fn); /* NULL = never */

ppa_err_t ppa_probe(void); /* is a PPA chip there? If so, also resets the drive */

/* One SCSI command at `id`. *got = data bytes stored. timeout_ms limits the
 * wait for the first data or status byte, and for each later data byte. After an error past
 * selection the drive is reset, so the next command starts clean. */
ppa_err_t ppa_command(uint8_t id, const uint8_t *cdb, size_t cdb_len, uint32_t timeout_ms, uint8_t *in,
                      size_t cap, size_t *got, uint8_t *scsi_status);

/* The same for a command that sends data to the drive. Only the MODE SELECT form
 * of the rescue spec is allowed. */
ppa_err_t ppa_command_out(uint8_t id, const uint8_t *cdb, size_t cdb_len, uint32_t timeout_ms,
                          const uint8_t *out, size_t out_len, uint8_t *scsi_status);

/* Where the last call stopped, and the last status register seen there. */
const char *ppa_last_step(void);
uint8_t ppa_last_status(void);

#endif
