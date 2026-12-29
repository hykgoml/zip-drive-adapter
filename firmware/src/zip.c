#include "zip.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bus.h"
#include "console.h"
#include "disk.h"
#include "gpio_hal.h"
#include "imm_probe.h"
#include "io.h"
#include "leds.h"
#include "ppa.h"
#include "ppa_port.h"
#include "scan.h"
#include "zip_session.h"

#define INQUIRY_LEN 36u
#define ROUNDS      3
#define ROUND_WAIT_MS 250u
#define SCSI_STATUS_MASK 0x3Eu
#define SCSI_BUSY 0x08u
#define SPIN_UP_US 15000000u
#define EJECT_US   5000000u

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
            ppa_err_t err = ppa_command(*id, CDB, sizeof CDB, 1000, data, INQUIRY_LEN, got, scsi_status);
            if (err != PPA_NO_TARGET) return err;
        }
    }
    return PPA_NO_TARGET;
}

static const char *stopped_at(const char *why) {
    snprintf(msg, sizeof msg, "stopped at %s: %s, status 0x%02X", ppa_last_step(), why, ppa_last_status());
    return msg;
}

static const char *link_error(ppa_err_t err) {
    switch (err) {
    case PPA_CANCELLED: return "cancelled";
    case PPA_FAULT: return NULL; /* the console reports the fault */
    case PPA_NO_TARGET: return stopped_at("no answer");
    case PPA_REFUSED: return "the driver refused to send this command";
    case PPA_TIMEOUT: return stopped_at("timeout");
    case PPA_OVERRUN: return stopped_at("too much data");
    default: return stopped_at("unexpected phase");
    }
}

static const char *status_error(uint8_t scsi_status) {
    snprintf(msg, sizeof msg, "SCSI status 0x%02X", scsi_status);
    return msg;
}

static const char *short_reply(size_t got, size_t want) {
    snprintf(msg, sizeof msg, "short reply: %u of %u bytes", (unsigned)got, (unsigned)want);
    return msg;
}

static const char *find_and_work(zip_work_fn work, bool verbose) {
    ppa_err_t err = ppa_probe();
    if (err == PPA_FAULT) return NULL;
    if (err != PPA_OK) {
        if (imm_probe()) return "newer IMM drive found; this firmware can't talk to it yet";
        snprintf(msg, sizeof msg,
                 "no drive answered; check its power and that it is in the port marked \"zip\" (status 0x%02X)",
                 ppa_last_status());
        return msg;
    }
    if (verbose) out_printf("PPA interface: found\n");

    uint8_t id, inquiry[INQUIRY_LEN], scsi_status = 0;
    size_t got = 0;
    err = find_and_inquire(&id, inquiry, &got, &scsi_status);
    if (err == PPA_NO_TARGET) {
        snprintf(msg, sizeof msg, "PPA interface found, but no drive selected (status 0x%02X)", ppa_last_status());
        return msg;
    }
    if (err != PPA_OK) return link_error(err);
    if (scsi_status & SCSI_STATUS_MASK) {
        snprintf(msg, sizeof msg, "drive refused INQUIRY (SCSI status 0x%02X)", scsi_status);
        return msg;
    }
    if (got < INQUIRY_LEN) return short_reply(got, INQUIRY_LEN);
    return work(id, inquiry);
}

const char *zip_session(bool force, zip_work_fn work, bool verbose) {
    if (force) out_printf("force: jumper check skipped\n");
    bus_safe();
    bus_oe_data(true);
    const char *err = force ? NULL : scan_ctrl_to_data_refusal(true);
    if (!err && !bus_faulted()) {
        bus_data_dir_out(0);
        ppa_port_ctrl(0xC);
        ppa_set_cancel(cancelled);
        err = find_and_work(work, verbose);
        ppa_set_cancel(NULL);
    }
    bus_safe();
    return bus_faulted() ? NULL : err;
}

/* ---- zip ---- */

static const char *show_id(uint8_t id, const uint8_t *inquiry) {
    char vendor[9], product[17], version[5];
    leds_flash_read();
    out_printf("Drive: SCSI ID %u\n", id);
    out_printf("Vendor: %s   Product: %s   Version: %s\n", field(vendor, inquiry + 8, 8),
               field(product, inquiry + 16, 16), field(version, inquiry + 32, 4));
    return NULL;
}

const char *zip_run(bool force) { return zip_session(force, show_id, true); }

/* ---- disk and read ---- */

static bool sense_is(const disk_result_t *r, uint8_t key, uint8_t asc) {
    return r->err == DISK_SENSE && r->key == key && r->asc == asc;
}

static bool spinning_up(const disk_result_t *r) { return sense_is(r, 2, 0x04) && r->ascq == 0x01; }

const char *zip_disk_error(const disk_result_t *r) {
    static const char *const KEY[] = {[1] = "a recovered error", [2] = "not ready", [3] = "a disk read error", [4] = "a drive hardware error",
                                      [5] = "an invalid request", [6] = "a reset or disk change"};
    if (r->err == DISK_LINK) return link_error(r->link);
    if (r->err == DISK_STATUS) return status_error(r->scsi_status);
    if (r->err == DISK_SHORT) return short_reply(r->got, r->want);
    if (r->err == DISK_ODD) return "unexpected reply from the drive";
    if (sense_is(r, 2, 0x3A)) return "no disk in the drive";
    if (spinning_up(r)) return "the disk is still spinning up; try again";
    const char *text = r->key < sizeof KEY / sizeof KEY[0] ? KEY[r->key] : NULL;
    snprintf(msg, sizeof msg, "drive reports %s (sense %X/%02X/%02X)", text ? text : "an error", r->key, r->asc,
             r->ascq);
    return msg;
}

/* Repeats a command until the disk is ready for it. False = *err is set. */
static bool when_ready(disk_result_t (*cmd)(uint8_t), uint8_t id, const char **err) {
    uint64_t start = hal_time_us();
    bool told = false;
    for (;;) {
        disk_result_t r = cmd(id);
        if (r.err == DISK_OK) return true;
        bool busy = r.err == DISK_STATUS && (r.scsi_status & SCSI_STATUS_MASK) == SCSI_BUSY;
        bool attention = r.err == DISK_SENSE && r.key == 6; /* just reset, or disk changed */
        if ((!busy && !attention && !spinning_up(&r)) || hal_time_us() - start >= SPIN_UP_US) {
            *err = zip_disk_error(&r);
            return false;
        }
        if (spinning_up(&r) && !told) {
            out_printf("waiting for the disk to spin up\n");
            told = true;
        }
        if (pause_cancelled()) {
            *err = "cancelled";
            return false;
        }
    }
}

bool zip_open_disk(uint8_t id, uint32_t *blocks, uint32_t *block_size, const char **err) {
    if (!when_ready(disk_test_ready, id, err)) return false;
    disk_result_t r = disk_capacity(id, blocks, block_size);
    if (r.err != DISK_OK) *err = zip_disk_error(&r);
    return r.err == DISK_OK;
}

static const char *show_disk(uint8_t id, const uint8_t *inquiry) {
    (void)inquiry;
    uint32_t blocks, block_size;
    const char *err;
    if (!zip_open_disk(id, &blocks, &block_size, &err)) return err;
    leds_flash_read();
    out_printf("Disk: ready\n");
    out_printf("Size: %lu blocks of %lu bytes (%lu MB)\n", (unsigned long)blocks, (unsigned long)block_size,
               (unsigned long)((uint64_t)blocks * block_size / 1000000u));
    return NULL;
}

const char *zip_disk_run(bool force) { return zip_session(force, show_disk, false); }

static uint32_t wanted_block;
static uint8_t block_a[DISK_BLOCK], block_b[DISK_BLOCK]; /* too big for the stack */

void zip_dump(const char *indent, const uint8_t *d, size_t n) {
    for (size_t off = 0; off < n; off += 16) {
        char hex[16 * 3 + 1], text[17];
        size_t i;
        for (i = 0; i < 16; i++) {
            if (off + i >= n) {
                memcpy(hex + 3 * i, "   ", 4);
                continue;
            }
            uint8_t b = d[off + i];
            snprintf(hex + 3 * i, 4, " %02X", b);
            text[i] = (b >= 0x20 && b <= 0x7E) ? (char)b : '.';
        }
        text[n - off < 16 ? n - off : 16] = '\0';
        out_printf("%s%04X %s  %s\n", indent, (unsigned)off, hex, text);
    }
}

static const char *show_block(uint8_t id, const uint8_t *inquiry) {
    (void)inquiry;
    uint32_t blocks, block_size;
    const char *err;
    if (!zip_open_disk(id, &blocks, &block_size, &err)) return err;
    if (block_size != DISK_BLOCK) {
        snprintf(msg, sizeof msg, "unsupported block size: %lu bytes", (unsigned long)block_size);
        return msg;
    }
    if (wanted_block >= blocks) {
        snprintf(msg, sizeof msg, "block %lu is past the end (last block is %lu)", (unsigned long)wanted_block,
                 (unsigned long)(blocks - 1u));
        return msg;
    }
    disk_result_t r = disk_read_block(id, wanted_block, block_a);
    if (r.err == DISK_OK) r = disk_read_block(id, wanted_block, block_b);
    if (r.err != DISK_OK) return zip_disk_error(&r);
    leds_flash_read();
    for (unsigned i = 0; i < DISK_BLOCK; i++) {
        if (block_a[i] == block_b[i]) continue;
        snprintf(msg, sizeof msg, "the two reads differ, first at byte %u; check the connection", i);
        return msg;
    }
    out_printf("Block %lu of %lu\n", (unsigned long)wanted_block, (unsigned long)blocks);
    zip_dump("", block_a, DISK_BLOCK);
    out_printf("both reads match\n");
    return NULL;
}

const char *zip_read_run(uint32_t block, bool force) {
    wanted_block = block;
    return zip_session(force, show_block, false);
}

/* ---- eject ---- */

static const char *eject_disk(uint8_t id, const uint8_t *inquiry) {
    (void)inquiry;
    const char *err;
    if (!when_ready(disk_eject, id, &err)) return err;
    uint64_t start = hal_time_us();
    do { /* gone once the drive says so */
        disk_result_t r = disk_test_ready(id);
        if (r.err == DISK_LINK) return zip_disk_error(&r);
        if (sense_is(&r, 2, 0x3A)) {
            out_printf("Disk: ejected\n");
            return NULL;
        }
        if (pause_cancelled()) return "cancelled";
    } while (hal_time_us() - start < EJECT_US);
    return "the drive accepted the eject, but the disk is still in";
}

const char *zip_eject_run(bool force) { return zip_session(force, eject_disk, false); }
