#include "zip.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "bus.h"
#include "console.h"
#include "imm_probe.h"
#include "io.h"
#include "leds.h"
#include "ppa.h"
#include "ppa_port.h"
#include "scan.h"

#define INQUIRY_LEN 36u
#define ROUNDS      3
#define ROUND_WAIT_MS 250u
#define SCSI_STATUS_MASK 0x3Eu

static char msg[120];

static bool cancelled(void) {
    leds_poll();
    return console_poll_key() >= 0 || !io_connected();
}

/* A fixed-width text field: printable, trailing spaces trimmed. */
static const char *field(char *out, const uint8_t *in, size_t n) {
    size_t len = 0;
    for (size_t i = 0; i < n; i++) {
        out[i] = (in[i] >= 0x20 && in[i] <= 0x7E) ? (char)in[i] : '.';
        if (out[i] != ' ') len = i + 1;
    }
    out[len] = '\0';
    return out;
}

static bool pause_cancelled(void) {
    for (uint32_t ms = 0; ms < ROUND_WAIT_MS; ms += 10) {
        if (cancelled()) return true;
        bus_wait_us(10000);
    }
    return false;
}

/* INQUIRY at each ID until one answers. The drive was just reset, so an ID
 * that stays quiet gets another chance. */
static ppa_err_t find_and_inquire(uint8_t *id, uint8_t *data, size_t *got, uint8_t *scsi_status) {
    static const uint8_t CDB[6] = {0x12, 0, 0, 0, INQUIRY_LEN, 0};
    static const uint8_t IDS[] = {6, 0, 1, 2, 3, 4, 5}; /* 7 is the host */
    for (int round = 0; round < ROUNDS; round++) {
        if (round > 0 && pause_cancelled()) return PPA_CANCELLED;
        for (size_t i = 0; i < sizeof IDS; i++) {
            *id = IDS[i];
            ppa_err_t err = ppa_command(*id, CDB, sizeof CDB, data, INQUIRY_LEN, got, scsi_status);
            if (err != PPA_NO_TARGET) return err;
        }
    }
    return PPA_NO_TARGET;
}

static const char *stopped_at(const char *why) {
    snprintf(msg, sizeof msg, "stopped at %s: %s, status 0x%02X", ppa_last_step(), why, ppa_last_status());
    return msg;
}

static const char *talk(void) {
    ppa_err_t err = ppa_probe();
    if (err == PPA_FAULT) return NULL; /* the console reports the fault */
    if (err != PPA_OK) {
        if (imm_probe()) return "newer IMM drive found; this firmware can't talk to it yet";
        snprintf(msg, sizeof msg,
                 "no drive answered; check its power and that it is in the port marked \"zip\" (status 0x%02X)",
                 ppa_last_status());
        return msg;
    }
    out_printf("PPA interface: found\n");

    uint8_t id, data[INQUIRY_LEN], scsi_status = 0;
    size_t got = 0;
    switch (find_and_inquire(&id, data, &got, &scsi_status)) {
    case PPA_OK: break;
    case PPA_NO_TARGET:
        snprintf(msg, sizeof msg, "PPA interface found, but no drive selected (status 0x%02X)", ppa_last_status());
        return msg;
    case PPA_CANCELLED: return "cancelled";
    case PPA_TIMEOUT: return stopped_at("timeout");
    case PPA_OVERRUN: return stopped_at("too much data");
    case PPA_FAULT: return NULL;
    default: return stopped_at("unexpected phase");
    }
    if (scsi_status & SCSI_STATUS_MASK) {
        snprintf(msg, sizeof msg, "drive refused INQUIRY (SCSI status 0x%02X)", scsi_status);
        return msg;
    }
    if (got < INQUIRY_LEN) {
        snprintf(msg, sizeof msg, "short reply: %u of %u bytes", (unsigned)got, INQUIRY_LEN);
        return msg;
    }
    leds_flash_read();
    char vendor[9], product[17], version[5];
    out_printf("Drive: SCSI ID %u\n", id);
    out_printf("Vendor: %s   Product: %s   Version: %s\n", field(vendor, data + 8, 8),
               field(product, data + 16, 16), field(version, data + 32, 4));
    return NULL;
}

const char *zip_run(bool force) {
    if (force) out_printf("force: jumper check skipped\n");
    bus_safe();
    bus_oe_data(true);
    const char *err = force ? NULL : scan_ctrl_to_data_refusal(true);
    if (!err && !bus_faulted()) {
        bus_data_dir_out(0);
        ppa_port_ctrl(0xC);
        ppa_set_cancel(cancelled);
        err = talk();
        ppa_set_cancel(NULL);
    }
    bus_safe();
    return bus_faulted() ? NULL : err;
}
