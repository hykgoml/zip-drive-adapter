#include "rescue.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bus.h"
#include "console.h"
#include "disk.h"
#include "gpio_hal.h"
#include "io.h"
#include "leds.h"
#include "ppa.h"
#include "zip_session.h"

#define GENTLE_RETRIES 3u
#define RESTORE_US 5000000u

typedef enum {
    RESTORED_BY_RESET,
    RESTORED_BY_US,  /* the reset left the rescue settings on */
    RESTORED_UNSEEN, /* sent back without knowing what the reset did */
    NOT_RESTORED,
} restored_t;

static uint8_t buf[DISK_CHUNK * DISK_BLOCK]; /* 32 KB */
static char msg[120];
static uint8_t drive_retries; /* the drive's own number */
static bool last_resort;      /* 'h' was asked for */

static bool same(const uint8_t *a, const uint8_t *b) { return memcmp(a, b, DISK_RECOVERY_LEN) == 0; }

static void show(const char *when, const uint8_t *s) {
    out_printf("%s swap weak blocks %s, %u read retries (%02X %02X)\n", when, (s[0] & DISK_ARRE) ? "on" : "off", s[1],
               s[0], s[1]);
}

/* Reads the settings, trying twice. */
static bool read_settings(uint8_t id, uint8_t *now) {
    return disk_get_recovery(id, now).err == DISK_OK || disk_get_recovery(id, now).err == DISK_OK;
}

static restored_t restore_now(uint8_t id, const uint8_t *original) {
    uint8_t now[DISK_RECOVERY_LEN];
    bool was_reset = false;
    for (int i = 0; i < 3 && !was_reset; i++) was_reset = ppa_probe() == PPA_OK;
    uint64_t start = hal_time_us();
    while (disk_test_ready(id).err != DISK_OK) { /* the first answer is always "just reset" */
        if (bus_faulted() || hal_time_us() - start >= RESTORE_US) break; /* settings may still answer */
        leds_poll();
        bus_wait_us(100000);
    }
    bool known = read_settings(id, now);
    if (known && same(now, original)) return RESTORED_BY_RESET;
    if (disk_set_recovery(id, original).err != DISK_OK) return NOT_RESTORED;
    uint8_t after[DISK_RECOVERY_LEN];
    if (!read_settings(id, after) || !same(after, original)) return NOT_RESTORED;
    return known && was_reset ? RESTORED_BY_US : RESTORED_UNSEEN;
}

/* Resets the drive and makes sure that it has these settings. Can't be cancelled,
 * so it is less patient than usual: about 10 s at most. */
static restored_t restore(uint8_t id, const uint8_t *original) {
    ppa_set_cancel(NULL);
    disk_set_patience(1000);
    restored_t how = restore_now(id, original);
    disk_set_patience(0);
    return how;
}

/* Sends the settings and checks them. */
static const char *apply(uint8_t id, const uint8_t *wanted) {
    uint8_t now[DISK_RECOVERY_LEN];
    disk_result_t r = disk_set_recovery(id, wanted);
    if (r.err == DISK_OK) r = disk_get_recovery(id, now);
    if (r.err != DISK_OK) return zip_disk_error(&r);
    if (same(now, wanted)) return NULL;
    snprintf(msg, sizeof msg, "the drive did not take the settings (asked for %02X %02X, got %02X %02X)", wanted[0],
             wanted[1], now[0], now[1]);
    return msg;
}

/* What to do while the gentle settings are on. Returns NULL (done, or the bus
 * faulted) or an error message. */
typedef const char *(*gentle_fn)(uint8_t id, uint32_t blocks, const uint8_t *settings);

/* Turns the gentle settings on, does the work and always restores the settings.
 * NULL = done, with *how telling how they came back, or a bus fault. */
static const char *with_gentle_settings(uint8_t id, bool verbose, gentle_fn work, restored_t *how) {
    uint32_t blocks, block_size;
    const char *err;
    *how = NOT_RESTORED;
    if (!zip_open_disk(id, &blocks, &block_size, &err)) return err;
    if (block_size != DISK_BLOCK) {
        snprintf(msg, sizeof msg, "unsupported block size: %lu bytes", (unsigned long)block_size);
        return msg;
    }

    uint8_t original[DISK_RECOVERY_LEN], wanted[DISK_RECOVERY_LEN];
    disk_result_t r = disk_get_recovery(id, original);
    if (r.err != DISK_OK) return zip_disk_error(&r);
    if (verbose) show("Settings now:   ", original);
    memcpy(wanted, original, sizeof wanted);
    wanted[0] &= (uint8_t)~DISK_ARRE;
    wanted[1] = GENTLE_RETRIES;
    /* Left over from an earlier run? Then the original ones are unknown. */
    if (!(original[0] & DISK_ARRE) || same(wanted, original))
        return "the rescue settings are already on; turn the drive's power off and on, then try again";

    drive_retries = original[1];
    err = apply(id, wanted);
    if (!err && !bus_faulted()) err = work(id, blocks, wanted);
    *how = restore(id, original);
    if (bus_faulted()) {
        out_printf("The drive may still have the rescue settings: turn its power off and on.\n");
        return NULL;
    }
    if (*how == NOT_RESTORED) return "could not confirm the original settings; turn the drive's power off and on";
    return err;
}

/* ---- rescue check ---- */

static const char *read_one(uint8_t id, uint32_t blocks, const uint8_t *settings) {
    (void)blocks;
    show("Rescue settings:", settings);
    disk_result_t r = disk_read_block(id, 0, buf);
    if (r.err != DISK_OK) return zip_disk_error(&r);
    leds_flash_read();
    out_printf("Block 0: read OK\n");
    return NULL;
}

static const char *check(uint8_t id, const uint8_t *inquiry) {
    static const char *const HOW[] = {
        [RESTORED_BY_RESET] = "original settings are back",
        [RESTORED_BY_US] = "rescue settings remained; original settings sent back",
        [RESTORED_UNSEEN] = "settings could not be read; original settings sent back",
    };
    (void)inquiry;
    restored_t how;
    const char *err = with_gentle_settings(id, true, read_one, &how);
    if (err || bus_faulted()) return err;
    out_printf("After a reset:   %s\n", HOW[how]);
    return NULL;
}

const char *rescue_check_run(bool force) { return zip_session(force, check, false); }

/* ---- rescue serve ---- */

/* CRC-32 as in zlib, four bits at a time. */
static uint32_t crc32(const uint8_t *d, size_t n) {
    static const uint32_t T[16] = {0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4,
                                   0x4DB26158, 0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
                                   0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C};
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *d++;
        c = (c >> 4) ^ T[c & 15u];
        c = (c >> 4) ^ T[c & 15u];
    }
    return ~c;
}

/* Reads a decimal number and moves *p past it. */
static bool number(const char **p, uint32_t *v) {
    uint64_t x = 0;
    if (**p < '0' || **p > '9') return false;
    for (; **p >= '0' && **p <= '9'; (*p)++) {
        x = x * 10u + (uint64_t)(**p - '0');
        if (x > 0xFFFFFFFFu) return false;
    }
    *v = (uint32_t)x;
    return true;
}

/* The blocks that buf holds; count 0 = none. When the Mac asks for them again,
 * the data was damaged on USB, and the disk need not be read again. */
static uint32_t held_block, held_count;
static uint8_t held_sense[3]; /* key 0 = good data; else it came damaged, with this error */

static void send_damaged(void) {
    out_printf("B %lu 1 %08lx %X %02X %02X\n", (unsigned long)held_block, (unsigned long)crc32(buf, DISK_BLOCK),
               held_sense[0], held_sense[1], held_sense[2]);
    io_write_raw(buf, DISK_BLOCK);
}

/* "r <block> <count>". False = the session must end, *err says why. */
static bool answer_read(uint8_t id, uint32_t blocks, const char *p, const char **err) {
    uint32_t block, count;
    *err = "bad request";
    if (*p++ != ' ' || !number(&p, &block) || *p++ != ' ' || !number(&p, &count) || *p) return false;
    if (count == 0 || count > DISK_CHUNK || block >= blocks || count > blocks - block) return false;
    disk_result_t r = {.err = DISK_OK};
    if (block != held_block || count != held_count) {
        held_count = 0;
        memset(held_sense, 0, sizeof held_sense);
        r = disk_read_blocks(id, block, count, buf);
    } else if (held_sense[0]) {
        send_damaged();
        return true;
    }
    if (r.err == DISK_SENSE && r.key != 6) {
        if (last_resort && (r.key == 3 || r.key == 4) && count == 1 && r.got == DISK_BLOCK) {
            held_block = block; /* damaged, but better than nothing */
            held_count = 1;
            memcpy(held_sense, (uint8_t[]){r.key, r.asc, r.ascq}, 3);
            send_damaged();
            return true;
        }
        out_printf("E %X %02X %02X\n", r.key, r.asc, r.ascq);
        return true;
    }
    if (r.err != DISK_OK) { /* link error, reset or disk change: the settings may be gone */
        *err = zip_disk_error(&r);
        return false;
    }
    held_block = block;
    held_count = count;
    leds_flash_read();
    out_printf("D %lu %lu %08lx\n", (unsigned long)block, (unsigned long)count,
               (unsigned long)crc32(buf, count * DISK_BLOCK));
    io_write_raw(buf, count * DISK_BLOCK);
    return true;
}

static bool answer_status(uint8_t id, const char **err) {
    static const uint8_t CDB[6] = {0x06, 0, 0x02, 0, 0x3F, 0};
    held_count = 0;
    disk_result_t r = disk_query(id, CDB, sizeof CDB, buf, 0x3F);
    if (r.err == DISK_LINK || (r.err == DISK_SENSE && r.key == 6)) {
        *err = zip_disk_error(&r);
        return false;
    }
    if (r.err != DISK_OK || r.got == 0) {
        out_printf("S -\n");
        return true;
    }
    char hex[2 * 0x3F + 1];
    for (size_t i = 0; i < r.got; i++) snprintf(hex + 2 * i, 3, "%02X", buf[i]);
    out_printf("S %s\n", hex);
    return true;
}

/* The next request line: true = line is complete. False = stop, *err NULL or why. */
static bool next_request(char *line, size_t size, const char **err) {
    size_t len = 0;
    *err = NULL;
    for (;;) {
        int c = console_poll_key();
        if (c < 0) {
            if (bus_faulted()) return false;
            if (!io_connected()) {
                *err = "cancelled";
                return false;
            }
            leds_poll();
            bus_wait_us(100);
        } else if (c == 0x1B || c == 0x03) {
            return false;
        } else if (c == '\n' || c == '\r') {
            line[len] = '\0';
            return true;
        } else if (len + 1 < size) {
            line[len++] = (char)c;
        } else {
            *err = "bad request";
            return false;
        }
    }
}

/* 'h': for the last try at bad blocks, the drive's own retries and "return bad data". */
static const char *use_last_resort(uint8_t id, const uint8_t *gentle) {
    uint8_t s[DISK_RECOVERY_LEN];
    memcpy(s, gentle, sizeof s);
    s[0] |= DISK_TB;
    s[1] = drive_retries;
    const char *err = apply(id, s);
    if (err || bus_faulted()) return err;
    last_resort = true;
    held_count = 0;
    out_printf("H\n");
    return NULL;
}

static const char *serve(uint8_t id, uint32_t blocks, const uint8_t *settings) {
    char line[32];
    const char *err;
    held_count = 0;
    last_resort = false;
    out_printf("RESCUE 2 %lu %u\n", (unsigned long)blocks, DISK_BLOCK);
    while (next_request(line, sizeof line, &err)) {
        if (strcmp(line, "q") == 0) return NULL;
        if (strcmp(line, "s") == 0) {
            if (!answer_status(id, &err)) return err;
        } else if (strcmp(line, "h") == 0) {
            if ((err = use_last_resort(id, settings)) != NULL || bus_faulted()) return err;
        } else if (line[0] == 'r') {
            if (!answer_read(id, blocks, line + 1, &err)) return err;
        } else {
            return "bad request";
        }
    }
    return err;
}

static const char *serve_session(uint8_t id, const uint8_t *inquiry) {
    (void)inquiry;
    restored_t how;
    return with_gentle_settings(id, false, serve, &how);
}

const char *rescue_serve_run(bool force) { return zip_session(force, serve_session, false); }
