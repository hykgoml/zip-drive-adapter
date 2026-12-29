#ifndef PPA_PORT_H
#define PPA_PORT_H

#include <stdint.h>

/* The parallel port as the PPA/IMM sequences see it: PC register values.
 * A PC inverts /STROBE, /AUTOFD, /SELIN and BUSY in hardware; this board
 * inverts nothing. This file is the only place that translates.
 *
 * Control: bit 0 = strobe, 1 = autofd, 2 = init, 3 = selin.
 * Status:  bit 7 = not BUSY, 6 = /ACK, 5 = PE, 4 = SELECT, 3 = /ERROR. */

void ppa_port_data(uint8_t v);  /* then at least 2 us settle */
/* Then at least 2 us settle. Bit 0 set with bit 3 clear tells the drive to drive the
 * data lines: a bus fault while our data direction is out. */
void ppa_port_ctrl(uint8_t c);
uint8_t ppa_port_status(void);

#endif
