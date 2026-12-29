#include <stdlib.h>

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

#define UNCONFIRMED "error: could not confirm the original settings; turn the drive's power off and on\n"

/* Nobody may be left thinking that all is well. */
static void test_cannot_confirm(void) {
    setup();
    fake_zip.reset_keeps_mode = true;
    fake_zip.deaf_after = 7; /* silent right after MODE SELECT */
    CHECK_CONTAINS(run("rescue check"), UNCONFIRMED);
    CHECK(memcmp(fake_zip_mode(), GENTLE, 8) == 0);
    check_released();
}

/* The next run must not take the leftover settings for the original ones. */
static void test_leftover_settings_are_noticed(void) {
    test_cannot_confirm();
    fake_zip.deaf_after = 0;
    CHECK_CONTAINS(run("rescue check"),
                   "error: the rescue settings are already on; turn the drive's power off and on, then try again\n");
    CHECK_LACKS(fake_io_output(), "original settings are back");
    CHECK(fake_zip_mode_selects() == 1);
    check_released();
}

/* The drive takes every command but never finishes one. */
static void test_restore_is_limited(void) {
    setup();
    fake_zip.reset_keeps_mode = true;
    stop(-1, ZIP_STATUS, 0);
    fake_zip.stop_from = 8;
    uint64_t t0 = fake_now();
    CHECK_CONTAINS(run("rescue check"), UNCONFIRMED);
    CHECK(fake_now() - t0 < 22000000); /* 10 s of it before the restore */
    check_released();
}

/* Unreadable is not the same as "still changed". */
static void test_unreadable_after_reset(void) {
    setup();
    fake_zip.garbled_modes = 1;
    CHECK_CONTAINS(run("rescue check"), "After a reset:   original settings are back\nok\n");
    check_original();
    setup();
    fake_zip.garbled_modes = 2;
    CHECK_CONTAINS(run("rescue check"), "After a reset:   settings could not be read; original settings sent back\nok\n");
    check_original();
}

static void fault_at_read(const fake_call_t *c) {
    if (fake_zip_reads() == 1 && !bus_faulted()) bus_fault("test");
    fake_zip_on_op(c);
}

static void test_bus_fault_tells_about_the_settings(void) {
    setup();
    fake_on_op = fault_at_read;
    CHECK_CONTAINS(run("rescue check"),
                   "The drive may still have the rescue settings: turn its power off and on.\n");
    CHECK_CONTAINS(fake_io_output(), "FAULT: test");
}

static void test_no_disk(void) {
    setup();
    fake_zip.no_disk = true;
    CHECK_CONTAINS(run("rescue check"), "error: no disk in the drive\n");
    CHECK(fake_zip_mode_selects() == 0);
    check_original();
}

/* ---- serve ---- */

/* The Mac's side: sends the next request once the board has answered the last. */
static const char *const *script;
static size_t answered_len;
static uint8_t mode_while_serving[8];
static bool ignore_later; /* MODE SELECT stops working once serving */
static void mac(const fake_call_t *c) {
    if (*script && fake_io_output_len() != answered_len && !fake_zip_selected() &&
        strstr(fake_io_output(), "RESCUE 2 ")) {
        answered_len = fake_io_output_len();
        memcpy(mode_while_serving, fake_zip_mode(), 8);
        if (ignore_later) fake_zip.mode_ignored = true;
        fake_io_push(*script++);
    }
    event_later(c);
}

static const char *serve(const char *const *requests) {
    script = requests;
    answered_len = 0;
    event_at = 0;
    fake_on_op = mac;
    return run("rescue serve");
}

static uint32_t crc32_slow(const uint8_t *d, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *d++;
        for (int i = 0; i < 8; i++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

/* Checks a D answer at p; returns what follows it. */
static const char *check_data(const char *p, uint32_t block, uint32_t count) {
    static uint8_t want[64 * 512];
    char head[64];
    for (uint32_t b = 0; b < count; b++)
        for (int i = 0; i < 512; i++) want[b * 512 + (uint32_t)i] = fake_zip_disk_byte(block + b, i);
    int n = snprintf(head, sizeof head, "D %u %u %08x\n", (unsigned)block, (unsigned)count,
                     (unsigned)crc32_slow(want, count * 512));
    CHECK(strncmp(p, head, (size_t)n) == 0);
    CHECK(memcmp(p + n, want, count * 512) == 0);
    return p + n + count * 512;
}

static void test_serve_reads(void) {
    static const char *const REQ[] = {"r 0 1\n", "r 100 64\n", "r 196600 8\n", "q\n", NULL};
    CHECK(crc32_slow((const uint8_t *)"123456789", 9) == 0xCBF43926u);
    setup();
    const char *p = serve(REQ);
    CHECK(strncmp(p, "RESCUE 2 196608 512\n", 20) == 0);
    p = check_data(p + 20, 0, 1);
    p = check_data(p, 100, 64);
    p = check_data(p, 196600, 8);
    CHECK(strcmp(p, "ok\n") == 0);
    CHECK(fake_zip_reads() == 3 && memcmp(mode_while_serving, GENTLE, 8) == 0);
    check_original();
}

/* Asking again must not read the disk again: only USB can have damaged the data. */
static void test_serve_sends_again_without_reading(void) {
    static const char *const REQ[] = {"r 5 2\n", "r 5 2\n", "r 5 1\n", "s\n", "r 5 1\n", "q\n", NULL};
    static fake_query_t q = {.cdb = {0x06, 0, 0x02, 0, 0x3F, 0}, .sense = {5, 0x24, 0}};
    setup();
    fake_zip.queries = &q;
    fake_zip.n_queries = 1;
    const char *p = serve(REQ);
    p = check_data(p + 20, 5, 2);
    p = check_data(p, 5, 2);
    p = check_data(p, 5, 1);
    CHECK(strncmp(p, "S -\n", 4) == 0);
    p = check_data(p + 4, 5, 1);
    CHECK(strcmp(p, "ok\n") == 0);
    CHECK(fake_zip_reads() == 3);
    check_original();
}

static void test_serve_bad_block_goes_on(void) {
    static const char *const REQ[] = {"r 0 64\n", "r 0 40\n", "q\n", NULL};
    setup();
    fake_zip.bad_from = 50;
    fake_zip.bad_count = 1;
    const char *p = serve(REQ);
    CHECK(strncmp(p, "RESCUE 2 196608 512\nE 3 11 00\n", 30) == 0); /* and none of the 50 good blocks */
    p = check_data(p + 30, 0, 40);
    CHECK(strcmp(p, "ok\n") == 0);
    check_original();
}

/* 'h': the drive's own retries and "return bad data", with ARRE still off. */
static void last_resort(uint8_t key) {
    static const char *const REQ[] = {"r 50 1\n", "h\n", "r 50 1\n", "r 50 1\n", "r 49 2\n", "r 49 1\n", "q\n", NULL};
    static const uint8_t HARD[8] = {0x01, 0x06, 0xA8, 0x16};
    uint8_t want[512];
    char head[64];
    setup();
    fake_zip.bad_from = 50;
    fake_zip.bad_count = 1;
    fake_zip.bad_sense[0] = key;
    fake_zip.bad_sense[1] = 0x11;
    for (int i = 0; i < 512; i++) want[i] = i >= 100 && i < 108 ? 0xEE : fake_zip_disk_byte(50, i);
    int n = snprintf(head, sizeof head, "B 50 1 %08x %u 11 00\n", (unsigned)crc32_slow(want, 512), key);
    char err[16];
    snprintf(err, sizeof err, "E %u 11 00\nH\n", key);
    const char *p = serve(REQ) + 20;
    CHECK(strncmp(p, err, 12) == 0);
    p += 12;
    for (int i = 0; i < 2; i++) {
        CHECK(strncmp(p, head, (size_t)n) == 0 && memcmp(p + n, want, 512) == 0);
        p += n + 512;
    }
    CHECK(strncmp(p, err, 10) == 0); /* only single blocks may come damaged */
    p = check_data(p + 10, 49, 1);
    CHECK(strcmp(p, "ok\n") == 0);
    CHECK(memcmp(mode_while_serving, HARD, 8) == 0);
    CHECK(fake_zip_reads() == 4); /* the second time it comes from the buffer, still as damaged */
    check_original();
}

static void test_serve_last_resort(void) {
    last_resort(3);
    last_resort(4);
}

static void test_serve_last_resort_refused(void) {
    static const char *const REQ[] = {"h\n", "r 0 1\n", NULL}, *const ODD[] = {"h 1\n", NULL};
    setup();
    ignore_later = true;
    CHECK_CONTAINS(serve(REQ), "error: the drive did not take the settings");
    CHECK(fake_zip_reads() == 0);
    ignore_later = false;
    setup();
    CHECK_CONTAINS(serve(ODD), "error: bad request\n");
    check_original();
}

static void test_serve_status(void) {
    static const char *const REQ[] = {"s\n", "q\n", NULL};
    static fake_query_t q;
    memset(&q, 0, sizeof q);
    memcpy(q.cdb, "\x06\0\x02\0\x3F\0", 6);
    memcpy(q.sense, "\x05\x24\x00", 3);
    setup();
    fake_zip.queries = &q;
    fake_zip.n_queries = 1;
    CHECK(strcmp(serve(REQ), "RESCUE 2 196608 512\nS -\nok\n") == 0);
    check_original();
    memset(q.sense, 0, 3);
    q.reply_len = 63;
    memcpy(q.reply, "\x02\x3D\x00\xFF", 4);
    CHECK_CONTAINS(serve(REQ), "\nS 023D00FF0000");
    CHECK(strlen(strstr(fake_io_output(), "\nS ")) == 3 + 126 + 1 + 3);
    check_original();
}

static void test_serve_bad_requests(void) {
    static const char *const BAD[] = {"r 0 0\n", "r 0 65\n", "r 196608 1\n", "r 196600 9\n", "r 4294967295 2\n",
                                      "r 99999999999 1\n", "r 0\n", "r 0 1 2\n", "r -1 1\n", "x\n", "ss\n",
                                      "r 0000000000000000000000000000000000000000000000000 1\n"};
    for (size_t i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        const char *req[] = {BAD[i], NULL};
        setup();
        CHECK_CONTAINS(serve(req), "error: bad request\n");
        CHECK(fake_zip_reads() == 0);
        check_original();
    }
}

static void test_serve_ends_when_settings_may_be_lost(void) {
    static const char *const REQ[] = {"r 0 1\n", "r 1 1\n", NULL};
    setup();
    memcpy(fake_zip.read_sense, "\x06\x28\x00", 3); /* disk changed */
    CHECK_CONTAINS(serve(REQ), "error: drive reports a reset or disk change (sense 6/28/00)\n");
    CHECK(fake_zip_reads() == 1);
    check_original();
    setup();
    stop(0x28, ZIP_DATA, 100);
    fake_zip.wrong_phase = true;
    CHECK_CONTAINS(serve(REQ), "error: stopped at data: unexpected phase, status 0xC0\n");
    CHECK(fake_zip_reads() == 1);
    check_original();
}

/* ESC or a closed port, while idle and while reading. */
static void test_serve_stops(void) {
    static const char *const ESC[] = {"\x1B", NULL}, *const READ[] = {"r 0 1\n", NULL}, *const NONE[] = {NULL};
    setup();
    CHECK_CONTAINS(serve(ESC), "\nok\n");
    check_original();
    setup();
    script = NONE;
    answered_len = 0;
    unplug = true;
    event_at = fake_now() + 3000000;
    fake_on_op = mac;
    run("rescue serve");
    CHECK_CONTAINS(fake_io_output(), "\nerror: cancelled\n");
    check_original();
    for (int u = 0; u < 2; u++) {
        setup();
        stop(0x28, ZIP_DATA, 100);
        script = READ;
        answered_len = 0;
        unplug = u != 0;
        event_at = fake_now() + 3000000;
        fake_on_op = mac;
        CHECK_CONTAINS(run("rescue serve"), "\nerror: cancelled\n");
        CHECK(fake_zip_reads() == 1);
        check_original();
    }
}

static void test_serve_refuses_a_bad_start(void) {
    static const char *const REQ[] = {"q\n", NULL};
    setup();
    fake_zip.mode_ignored = true;
    CHECK_CONTAINS(serve(REQ), "error: the drive did not take the settings");
    CHECK_LACKS(fake_io_output(), "RESCUE 1");
    setup();
    fake_zip.block_size = 2048;
    CHECK_CONTAINS(serve(REQ), "error: unsupported block size: 2048 bytes\n");
    CHECK_LACKS(fake_io_output(), "RESCUE 1");
    CHECK(fake_zip_mode_selects() == 0);
}

static void test_arguments(void) {
    setup();
    CHECK_CONTAINS(run("rescue"), "error: missing action");
    CHECK_CONTAINS(run("rescue disk"), "error: the action must be check or serve");
    CHECK_CONTAINS(run("rescue check 1"), "error: after the action only 'force' is allowed");
    CHECK(fake_zip_selects() == 0);
    CHECK_CONTAINS(run("help"), "  rescue <check|serve> [force]");
}

/* Long simulated waits: ctest runs this in parts, as "test_rescue <part> <parts>". */
int main(int argc, char **argv) {
    int part = argc == 3 ? atoi(argv[1]) : 0, parts = argc == 3 ? atoi(argv[2]) : 1, n = 0;
#define PART(t) do { if (n++ % parts == part) RUN(t); } while (0)
    PART(test_reset_restores);
    PART(test_reset_does_not_restore);
    PART(test_change_refused);
    PART(test_change_ignored);
    PART(test_unusable_settings_reply);
    PART(test_read_error_still_restores);
    PART(test_link_error_while_sending);
    PART(test_cancel_still_restores);
    PART(test_cannot_confirm);
    PART(test_leftover_settings_are_noticed);
    PART(test_restore_is_limited);
    PART(test_unreadable_after_reset);
    PART(test_bus_fault_tells_about_the_settings);
    PART(test_no_disk);
    PART(test_serve_reads);
    PART(test_serve_sends_again_without_reading);
    PART(test_serve_bad_block_goes_on);
    PART(test_serve_last_resort);
    PART(test_serve_last_resort_refused);
    PART(test_serve_status);
    PART(test_serve_bad_requests);
    PART(test_serve_ends_when_settings_may_be_lost);
    PART(test_serve_stops);
    PART(test_serve_refuses_a_bad_start);
    PART(test_arguments);
    return test_report();
}
