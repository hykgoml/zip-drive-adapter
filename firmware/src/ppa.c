#include "ppa.h"

#include <string.h>

#include "bus.h"
#include "gpio_hal.h"
#include "ppa_port.h"

/* Status register, top bits: bit 7 = ready, bit 6 = target selected. */
#define READY_MASK 0xC0u
#define SELECTED   0x40u
#define LOOPBACK   0x08u /* /ERROR: a connected chip makes it follow autofd */

#define PHASE_DATA_IN 0xD0u /* drive has data to send */
#define PHASE_DATA_OUT 0xC0u /* drive wants data */
#define PHASE_STATUS  0xF0u /* drive has status to send */

#define SCSI_STATUS_MASK 0x3Eu

#define SELECT_US     5000u
#define START_US   1000000u /* first command byte */
#define BYTE_US      50000u /* between command bytes; optional message */
#define POLLS_PER_CANCEL 2048u /* about 2-6 ms */

static ppa_cancel_fn cancel_fn;
static const char *step = "";
static uint8_t last_r;

void ppa_set_cancel(ppa_cancel_fn fn) { cancel_fn = fn; }
const char *ppa_last_step(void) { return step; }
uint8_t ppa_last_status(void) { return last_r; }

static bool cancelled(void) { return cancel_fn && cancel_fn(); }

static uint8_t status(void) { return last_r = ppa_port_status(); }

static void connect(void) {
    static const uint8_t KEY[] = {0x00, 0x3C, 0x20, 0x8F};
    for (unsigned i = 0; i < sizeof KEY; i++) {
        ppa_port_data(KEY[i]);
        ppa_port_ctrl(0x4);
        ppa_port_ctrl(0x6);
        ppa_port_ctrl(0x4);
        ppa_port_ctrl(0xC);
    }
}

static void disconnect(void) {
    static const uint8_t KEY[] = {0x00, 0x3C, 0x20, 0x0F};
    for (unsigned i = 0; i < sizeof KEY; i++) {
        ppa_port_data(KEY[i]);
        ppa_port_ctrl(0xC);
        ppa_port_ctrl(0xE);
        ppa_port_ctrl(0xC);
        ppa_port_ctrl(0x4);
        ppa_port_ctrl(0xC);
    }
}

static void byte_out(uint8_t b) {
    ppa_port_data(b);
    ppa_port_ctrl(0xE);
    ppa_port_ctrl(0xC);
}

static uint8_t byte_in(void) {
    ppa_port_ctrl(0x4);
    uint8_t hi = ppa_port_status() & 0xF0u;
    ppa_port_ctrl(0x6);
    uint8_t lo = ppa_port_status() >> 4;
    ppa_port_ctrl(0xC);
    return hi | lo;
}

static void reset_pulse(void) { /* only while connected */
    ppa_port_data(0x40);
    ppa_port_ctrl(0x8);
    bus_wait_us(30);
    ppa_port_ctrl(0xC);
}

/* Disconnect with settling time, after a reset. */
static void settle(void) {
    bus_wait_us(1000);
    disconnect();
    bus_wait_us(1000);
}

/* A selected drive holds its SCSI bus until reset, even when disconnected. */
static void recover(void) {
    disconnect();
    connect();
    reset_pulse();
    settle();
}

ppa_err_t ppa_probe(void) {
    step = "probe";
    disconnect();
    connect();
    ppa_port_ctrl(0xE);
    bool found = (status() & LOOPBACK) != 0;
    ppa_port_ctrl(0xC);
    found = (status() & LOOPBACK) == 0 && found;
    if (found) reset_pulse();
    settle();
    if (bus_faulted()) return PPA_FAULT;
    return found ? PPA_OK : PPA_NOT_FOUND;
}

/* Waits until (status & mask) == want. */
static bool wait_status(uint8_t mask, uint8_t want, uint32_t us) {
    for (uint32_t t = 0; t <= us; t++) {
        if ((status() & mask) == want) return true;
        bus_wait_us(1);
    }
    return false;
}

static bool select_id(uint8_t id) {
    step = "select";
    if (!wait_status(SELECTED, 0, SELECT_US)) return false;
    byte_out((uint8_t)(1u << id));
    ppa_port_data(0x80); /* the host's own ID */
    ppa_port_ctrl(0x8);
    return wait_status(SELECTED, SELECTED, SELECT_US);
}

/* Waits for the drive; *phase = top four status bits. */
static ppa_err_t wait_ready(uint32_t us, uint8_t *phase) {
    uint64_t start = hal_time_us();
    for (uint32_t polls = 0;; polls++) {
        bool last = hal_time_us() - start >= us; /* one more look after the limit */
        uint8_t r = status();
        if (bus_faulted()) return PPA_FAULT;
        if ((r & READY_MASK) == READY_MASK) {
            *phase = r & 0xF0u;
            return PPA_OK;
        }
        if (last) return PPA_TIMEOUT;
        if (polls % POLLS_PER_CANCEL == 0 && cancelled()) return PPA_CANCELLED;
        bus_wait_us(1);
    }
}

/* Everything between selection and disconnect. Either out or in is used. */
static ppa_err_t transact(const uint8_t *cdb, size_t cdb_len, uint32_t timeout_us, const uint8_t *out,
                          size_t out_len, uint8_t *in, size_t cap, size_t *got, uint8_t *scsi_status) {
    ppa_err_t err;
    uint8_t phase;

    bool cut_short = false;
    size_t sent = 0;
    step = "command";
    ppa_port_ctrl(0xC);
    for (size_t i = 0; i < cdb_len; i++) {
        if ((err = wait_ready(i == 0 ? START_US : BYTE_US, &phase)) != PPA_OK) return err;
        /* A drive that dislikes a command byte may go straight to status. */
        if (i > 0 && phase == PHASE_STATUS) {
            cut_short = true;
            break;
        }
        if ((phase & 0x50u) != 0x40u) return PPA_BAD_PHASE; /* not taking bytes */
        byte_out(cdb[i]);
    }

    for (;;) {
        step = *got < cap || sent < out_len ? "data" : "status";
        if ((err = wait_ready(timeout_us, &phase)) != PPA_OK) return err;
        if (phase == PHASE_STATUS) break;
        step = "data";
        if (phase == PHASE_DATA_OUT && sent < out_len) {
            byte_out(out[sent++]);
            continue;
        }
        if (phase != PHASE_DATA_IN || out_len > 0) return PPA_BAD_PHASE;
        if (*got == cap) return PPA_OVERRUN;
        in[(*got)++] = byte_in();
    }

    step = "status";
    *scsi_status = byte_in();
    if ((cut_short || sent < out_len) && (*scsi_status & SCSI_STATUS_MASK) == 0) { /* GOOD for half a command? */
        step = "command";
        return PPA_BAD_PHASE;
    }
    err = wait_ready(BYTE_US, &phase); /* the message byte is optional */
    if (err == PPA_OK && phase == PHASE_STATUS) (void)byte_in();
    return err == PPA_TIMEOUT ? PPA_OK : err;
}

/* The commands this driver is willing to send. Everything else is refused, above
 * all writes and formats: add to this list only what can't harm a disk or drive. */
static bool allowed(const uint8_t *c, size_t len) {
    if (len == 0 || len != ((c[0] >> 5) == 0 ? 6u : 10u)) return false;
    switch (c[0]) {
    case 0x00: /* TEST UNIT READY */
    case 0x03: /* REQUEST SENSE */
    case 0x12: /* INQUIRY */
    case 0x1A: /* MODE SENSE(6) */
    case 0x25: /* READ CAPACITY */
    case 0x28: /* READ(10) */
    case 0x37: /* READ DEFECT DATA(10) */
    case 0x3E: /* READ LONG */
    case 0x4D: /* LOG SENSE */
        return true;
    case 0x06: /* Iomega status pages */
        return c[1] == 0 && (c[2] == 1 || c[2] == 2);
    case 0x1B: /* START STOP UNIT: eject only */
        return c[1] == 0 && c[2] == 0 && c[3] == 0 && c[4] == 0x02 && c[5] == 0;
    case 0x3C: /* READ BUFFER: descriptor only */
        return c[1] == 0x03;
    default:
        return false;
    }
}

/* Only mode page 01, for 512-byte blocks, with error correction left on. */
static bool allowed_out(const uint8_t *c, size_t len, const uint8_t *out, size_t out_len) {
    static const uint8_t SELECT[6] = {0x15, 0x10, 0, 0, 20, 0}; /* MODE SELECT(6), not saved */
    static const uint8_t HEAD[14] = {0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 2, 0, 0x01, 0x06};
    return len == sizeof SELECT && out_len == 20 && memcmp(c, SELECT, sizeof SELECT) == 0 &&
           memcmp(out, HEAD, sizeof HEAD) == 0 && (out[14] & 0x01u) == 0;
}

static ppa_err_t run(uint8_t id, const uint8_t *cdb, size_t cdb_len, uint32_t timeout_ms, const uint8_t *out,
                     size_t out_len, uint8_t *in, size_t cap, size_t *got, uint8_t *scsi_status) {
    step = "select";
    if (bus_faulted()) return PPA_FAULT;
    if (cancelled()) return PPA_CANCELLED;

    connect();
    if (!select_id(id)) {
        disconnect();
        return bus_faulted() ? PPA_FAULT : PPA_NO_TARGET;
    }
    ppa_err_t err = cancelled() ? PPA_CANCELLED
                                : transact(cdb, cdb_len, timeout_ms * 1000u, out, out_len, in, cap, got, scsi_status);
    if (err == PPA_OK) disconnect();
    else recover();
    return bus_faulted() ? PPA_FAULT : err;
}

ppa_err_t ppa_command(uint8_t id, const uint8_t *cdb, size_t cdb_len, uint32_t timeout_ms, uint8_t *in,
                      size_t cap, size_t *got, uint8_t *scsi_status) {
    *got = 0;
    if (!allowed(cdb, cdb_len)) return PPA_REFUSED;
    return run(id, cdb, cdb_len, timeout_ms, NULL, 0, in, cap, got, scsi_status);
}

ppa_err_t ppa_command_out(uint8_t id, const uint8_t *cdb, size_t cdb_len, uint32_t timeout_ms,
                          const uint8_t *out, size_t out_len, uint8_t *scsi_status) {
    size_t got = 0;
    if (!allowed_out(cdb, cdb_len, out, out_len)) return PPA_REFUSED;
    return run(id, cdb, cdb_len, timeout_ms, out, out_len, NULL, 0, &got, scsi_status);
}
