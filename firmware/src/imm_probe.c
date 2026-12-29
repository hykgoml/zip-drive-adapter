#include "imm_probe.h"

#include <stdint.h>

#include "bus.h"
#include "ppa_port.h"

#define CPP_SELECT   0xE0u /* select device 0, compatible mode */
#define CPP_DESELECT 0x30u /* deselect all devices */

static void data(uint8_t v) {
    ppa_port_data(v);
    bus_wait_us(10);
}

/* One command packet. True if the chip answers "connected". */
static bool cpp(uint8_t cmd) {
    ppa_port_ctrl(0xC);
    bus_wait_us(2);
    data(0xAA);
    data(0x55);
    data(0x00);
    data(0xFF);
    uint8_t s1 = ppa_port_status() & 0xB8u;
    data(0x87);
    uint8_t s2 = ppa_port_status() & 0xB8u;
    data(0x78);
    uint8_t s3 = ppa_port_status() & 0x38u;
    ppa_port_data(cmd);
    bus_wait_us(2);
    ppa_port_ctrl(0xC);
    bus_wait_us(10);
    ppa_port_ctrl(0xD);
    bus_wait_us(2);
    ppa_port_ctrl(0xC);
    bus_wait_us(10);
    data(0xFF);
    return s1 == 0xB8u && s2 == 0x18u && s3 == 0x30u;
}

bool imm_probe(void) {
    cpp(CPP_SELECT);
    cpp(CPP_DESELECT);
    bool found = cpp(CPP_SELECT);
    cpp(CPP_DESELECT);
    return found;
}
