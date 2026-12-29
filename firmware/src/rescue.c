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

static uint8_t block[DISK_BLOCK]; /* too big for the stack */
static char msg[120];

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

/* Sends the settings, checks them and reads a block with them. */
static const char *try_settings(uint8_t id, const uint8_t *wanted) {
    uint8_t now[DISK_RECOVERY_LEN];
    disk_result_t r = disk_set_recovery(id, wanted);
    if (r.err == DISK_OK) r = disk_get_recovery(id, now);
    if (r.err != DISK_OK) return zip_disk_error(&r);
    if (!same(now, wanted)) {
        snprintf(msg, sizeof msg, "the drive did not take the settings (asked for %02X %02X, got %02X %02X)", wanted[0],
                 wanted[1], now[0], now[1]);
        return msg;
    }
    show("Rescue settings:", now);
    r = disk_read_block(id, 0, block);
    if (r.err != DISK_OK) return zip_disk_error(&r);
    leds_flash_read();
    out_printf("Block 0: read OK\n");
    return NULL;
}

static const char *check(uint8_t id, const uint8_t *inquiry) {
    (void)inquiry;
    uint32_t blocks, block_size;
    const char *err;
    if (!zip_open_disk(id, &blocks, &block_size, &err)) return err;

    uint8_t original[DISK_RECOVERY_LEN], wanted[DISK_RECOVERY_LEN];
    disk_result_t r = disk_get_recovery(id, original);
    if (r.err != DISK_OK) return zip_disk_error(&r);
    show("Settings now:   ", original);
    memcpy(wanted, original, sizeof wanted);
    wanted[0] &= (uint8_t)~DISK_ARRE;
    wanted[1] = GENTLE_RETRIES;

    /* Left over from an earlier run? Then the original ones are unknown. */
    if (!(original[0] & DISK_ARRE) || same(wanted, original))
        return "the rescue settings are already on; turn the drive's power off and on, then try again";

    err = try_settings(id, wanted);
    restored_t how = restore(id, original);
    if (bus_faulted()) {
        out_printf("The drive may still have the rescue settings: turn its power off and on.\n");
        return NULL;
    }
    if (how == NOT_RESTORED) return "could not confirm the original settings; turn the drive's power off and on";
    if (err) return err;
    static const char *const HOW[] = {
        [RESTORED_BY_RESET] = "original settings are back",
        [RESTORED_BY_US] = "rescue settings remained; original settings sent back",
        [RESTORED_UNSEEN] = "settings could not be read; original settings sent back",
    };
    out_printf("After a reset:   %s\n", HOW[how]);
    return NULL;
}

const char *rescue_check_run(bool force) { return zip_session(force, check, false); }
