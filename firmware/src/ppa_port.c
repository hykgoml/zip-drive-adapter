#include "ppa_port.h"

#include "bus.h"

/* Register bits that a PC inverts between the register and the pin. */
#define CTRL_INVERT 0x0Bu /* /STROBE, /AUTOFD, /SELIN */

/* A wait of n us ends on the nth timer tick, so it only guarantees n-1. */
#define SETTLE_US 3u

void ppa_port_data(uint8_t v) {
    bus_data_write(v);
    bus_wait_us(SETTLE_US);
}

void ppa_port_ctrl(uint8_t c) {
    if ((c & 0x09u) == 0x01u && bus_data_is_out()) {
        bus_fault("control value would make the drive drive the data lines");
        return;
    }
    bus_ctrl_write((uint8_t)((c ^ CTRL_INVERT) & 0x0Fu));
    bus_wait_us(SETTLE_US);
}

uint8_t ppa_port_status(void) {
    uint8_t p = bus_status_read(); /* bit 0 = /ACK, 1 = BUSY, 2 = PE, 3 = SELECT, 4 = /ERROR */
    return (uint8_t)(((p & 0x02u) ? 0u : 0x80u) | ((p & 0x01u) ? 0x40u : 0u) | ((p & 0x04u) ? 0x20u : 0u) |
                     ((p & 0x08u) ? 0x10u : 0u) | ((p & 0x10u) ? 0x08u : 0u));
}
