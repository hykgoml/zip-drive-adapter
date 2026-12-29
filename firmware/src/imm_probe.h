#ifndef IMM_PROBE_H
#define IMM_PROBE_H

#include <stdbool.h>

/* Is a newer Zip (IMM interface: Zip Plus, late Zip 100, Zip 250) attached?
 * Identifies it only; never selects a drive. Needs the buffers on and the data
 * direction out. Written from the protocol used by Linux drivers/scsi/imm.c. */
bool imm_probe(void);

#endif
