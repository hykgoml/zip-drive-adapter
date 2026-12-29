#include "bus.h"
#include "console.h"
#include "fake_board.h"
#include "fake_io.h"
#include "fake_zip.h"
#include "leds.h"
#include "test.h"

int test_failures;

static const uint8_t ORIGINAL[8] = {0x01, 0x06, 0xC8, 0x16}, GENTLE[8] = {0x01, 0x06, 0x88, 0x03};

static void setup(void) {
    fake_reset(1);
    fake_io_reset();
    fake_io_set_idle_limit(100000000);
    leds_init();
    bus_init();
    console_init();
    fake_zip_attach(ZIP_PPA);
}

static const char *run(const char *cmd) {
    char line[64];
    snprintf(line, sizeof line, "%s", cmd);
    fake_io_clear_output();
    console_exec(line);
    return fake_io_output();
}

static void check_released(void) {
    if (fake_zip_errors()) fprintf(stderr, "    fake_zip: %s\n", fake_zip_last_error());
    CHECK(fake_zip_errors() == 0 && !fake_zip_connected() && !fake_zip_selected());
    CHECK(!fake_u1_enabled() && !bus_data_is_out() && !bus_faulted() && fake_fights == 0);
}

static void check_original(void) {
    CHECK(memcmp(fake_zip_mode(), ORIGINAL, 8) == 0);
    check_released();
}

#define HEAD "Settings now:    swap weak blocks on, 22 read retries (C8 16)\n" \
             "Rescue settings: swap weak blocks off, 3 read retries (88 03)\n" \
             "Block 0: read OK\n"

/* What the settings were when block 0 was read. */
static uint8_t mode_at_read[8];
static void watch_read(const fake_call_t *c) {
    static int seen;
    if (fake_zip_reads() != seen) memcpy(mode_at_read, fake_zip_mode(), 8);
    seen = fake_zip_reads();
    fake_zip_on_op(c);
}

static void test_reset_restores(void) {
    setup();
    fake_on_op = watch_read;
    CHECK(strcmp(run("rescue check"), HEAD "After a reset:   original settings are back\nok\n") == 0);
    CHECK(fake_zip_mode_selects() == 1 && fake_zip_reads() == 1);
    CHECK(memcmp(mode_at_read, GENTLE, 8) == 0);
    check_original();
    CHECK_CONTAINS(run("rescue check"), "original settings are back\nok\n"); /* repeatable */
    check_original();
}

static void test_reset_does_not_restore(void) {
    setup();
    fake_zip.reset_keeps_mode = true;
    CHECK(strcmp(run("rescue check"),
                 HEAD "After a reset:   rescue settings remained; original settings sent back\nok\n") == 0);
    CHECK(fake_zip_mode_selects() == 2);
    check_original();
}

static void test_change_refused(void) {
    setup();
    fake_zip.mode_refused = true;
    CHECK_CONTAINS(run("rescue check"), "error: drive reports an invalid request (sense 5/26/00)\n");
    CHECK(fake_zip_reads() == 0);
    check_original();
}

static void test_change_ignored(void) {
    setup();
    fake_zip.mode_ignored = true;
    CHECK_CONTAINS(run("rescue check"), "error: the drive did not take the settings (asked for 88 03, got C8 16)\n");
    CHECK(fake_zip_reads() == 0);
    check_original();
}

static void test_unusable_settings_reply(void) {
    setup();
    fake_zip.mode_short = true;
    CHECK_CONTAINS(run("rescue check"), "error: unexpected reply from the drive\n");
    CHECK(fake_zip_mode_selects() == 0);
    check_original();
}

static void test_read_error_still_restores(void) {
    for (int keep = 0; keep < 2; keep++) {
        setup();
        fake_zip.reset_keeps_mode = keep != 0;
        memcpy(fake_zip.read_sense, "\x03\x11\x00", 3);
        CHECK_CONTAINS(run("rescue check"), "error: drive reports a disk read error (sense 3/11/00)\n");
        CHECK_LACKS(fake_io_output(), "read OK");
        check_original();
    }
}

static void stop(int op, fake_zip_phase_t phase, int after) {
    fake_zip.stop = true;
    fake_zip.stop_op = op;
    fake_zip.stop_phase = phase;
    fake_zip.stop_after = after;
}

/* The drive hangs while taking the settings; the reset gets it back. */
static void test_link_error_while_sending(void) {
    setup();
    stop(0x15, ZIP_DATA_OUT, 7);
    CHECK_CONTAINS(run("rescue check"), "error: stopped at data: timeout, status 0x");
    check_original();
}

static uint64_t event_at;
static bool unplug;
static void event_later(const fake_call_t *c) {
    if (event_at && fake_now() >= event_at) {
        event_at = 0;
        if (unplug) fake_io_set_connected(false);
        else fake_io_push("x");
    }
    fake_zip_on_op(c);
}

/* A key or a USB disconnect during the read, when the gentle settings are on. */
static void test_cancel_still_restores(void) {
    for (int c = 0; c < 4; c++) {
        setup();
        unplug = c & 1;
        fake_zip.reset_keeps_mode = (c & 2) != 0;
        stop(0x28, ZIP_DATA, 100);
        event_at = fake_now() + 2000000;
        fake_on_op = event_later;
        CHECK_CONTAINS(run("rescue check"), "error: cancelled\n");
        CHECK(fake_zip_reads() == 1);
        check_original();
    }
}

/* Nobody may be left thinking that all is well. */
static void test_cannot_confirm(void) {
    setup();
    fake_zip.reset_keeps_mode = true;
    stop(0x28, ZIP_DATA, 100);
    fake_zip.deaf_after = 7; /* INQUIRY, TUR+sense, TUR, capacity, sense page, ... then silence */
    uint64_t t0 = fake_now();
    CHECK_CONTAINS(run("rescue check"),
                   "error: could not confirm the original settings; turn the drive's power off and on\n");
    CHECK(fake_now() - t0 < 25000000);
    check_released();
}

static void test_no_disk(void) {
    setup();
    fake_zip.no_disk = true;
    CHECK_CONTAINS(run("rescue check"), "error: no disk in the drive\n");
    CHECK(fake_zip_mode_selects() == 0);
    check_original();
}

static void test_arguments(void) {
    setup();
    CHECK_CONTAINS(run("rescue"), "error: the only action so far is 'check'");
    CHECK_CONTAINS(run("rescue disk"), "error: the only action so far is 'check'");
    CHECK_CONTAINS(run("rescue check 1"), "error: after 'check' only 'force' is allowed");
    CHECK(fake_zip_selects() == 0);
    CHECK_CONTAINS(run("help"), "  rescue check [force]");
}

int main(void) {
    RUN(test_reset_restores);
    RUN(test_reset_does_not_restore);
    RUN(test_change_refused);
    RUN(test_change_ignored);
    RUN(test_unusable_settings_reply);
    RUN(test_read_error_still_restores);
    RUN(test_link_error_while_sending);
    RUN(test_cancel_still_restores);
    RUN(test_cannot_confirm);
    RUN(test_no_disk);
    RUN(test_arguments);
    return test_report();
}
