#include "bus.h"
#include "console.h"
#include "fake_board.h"
#include "fake_io.h"
#include "fake_zip.h"
#include "leds.h"
#include "test.h"

int test_failures;

/* The spec's list, written out again on purpose. */
enum { STATUS, FORMAT, ERR_CUR, ERR_CHG, IOM_CUR, IOM_CHG, ALL_PAGES, DEFECTS, BUFFER, LOGS, READ_LONG, N };
static const uint8_t CDBS[N][10] = {
    {0x06, 0, 0x02, 0, 0x3F, 0},
    {0x06, 0, 0x01, 0, 0x40, 0},
    {0x1A, 0, 0x01, 0, 0x40, 0},
    {0x1A, 0, 0x41, 0, 0x40, 0},
    {0x1A, 0, 0x2F, 0, 0x40, 0},
    {0x1A, 0, 0x6F, 0, 0x40, 0},
    {0x1A, 0, 0x3F, 0, 0xFF, 0},
    {0x37, 0, 0x1D, 0, 0, 0, 0, 0, 0x04, 0},
    {0x3C, 0x03, 0, 0, 0, 0, 0, 0, 0x04, 0},
    {0x4D, 0, 0x40, 0, 0, 0, 0, 0, 0x40, 0},
    {0x3E, 0, 0, 0, 0, 0, 0, 0, 0, 0},
};
static fake_query_t q[N];

static void reply(int i, const void *data, size_t n) {
    memset(q[i].sense, 0, 3);
    memset(q[i].reply, 0, sizeof q[i].reply);
    memcpy(q[i].reply, data, n);
    q[i].reply_len = n;
}

/* Published example (philpem.me.uk), 63 bytes. */
static const uint8_t DISK_STATUS_EXAMPLE[63] = {
    0x02, 0x3D, 0x00, 0x02, 0x00, 0x00, 0x02, 0xFF, 0xFF, 0x00, 0x00, 0x02, 0x00, 0x00, 0x75, 0x00,
    0x09, 0x00, 0x7E, 0x00, 0x00, 0x00, '1',  '0',  '8',  '1',  '9',  '0',  '4',  '1',  '5',  '0',
};
static const uint8_t ERROR_PAGE[] = {0x13, 0, 0, 8, 0, 0, 0, 0, 0, 0, 2, 0, 0x01, 0x06, 0xC0, 0x16, 0, 0, 0, 0};
static const uint8_t IOMEGA_PAGE[] = {0x11, 0, 0, 8, 0, 0, 0, 0, 0, 0, 2, 0, 0x2F, 0x04, 0x5C, 0x0F, 0xFF, 0x0F};

static void setup(void) { /* every query: not supported */
    fake_reset(1);
    fake_io_reset();
    fake_io_set_idle_limit(1000000);
    leds_init();
    bus_init();
    console_init();
    fake_zip_attach(ZIP_PPA);
    memset(q, 0, sizeof q);
    for (int i = 0; i < N; i++) {
        memcpy(q[i].cdb, CDBS[i], 10);
        memcpy(q[i].sense, "\x05\x20\x00", 3);
    }
    fake_zip.queries = q;
    fake_zip.n_queries = N;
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

static void check_all_asked_once(void) {
    for (int i = 0; i < N; i++) CHECK(q[i].hits == 1);
}

static void test_nothing_supported(void) {
    setup();
    CHECK(strcmp(run("features"),
                 "Iomega disk status: not supported\n"
                 "Iomega format status: not supported\n"
                 "Error recovery settings: not supported\n"
                 "Error recovery settings, changeable: not supported\n"
                 "Iomega settings: not supported\n"
                 "Iomega settings, changeable: not supported\n"
                 "All settings pages: not supported\n"
                 "Defect list: not supported\n"
                 "Drive memory (READ BUFFER): not supported\n"
                 "Log pages: not supported\n"
                 "Read with ECC (READ LONG): not supported\n"
                 "ok\n") == 0);
    check_all_asked_once();
    CHECK(fake_zip_resets() == 1); /* only the probe's */
    check_released();
}

static void test_refusals_are_told_apart(void) {
    setup();
    memcpy(q[FORMAT].sense, "\x05\x24\x00", 3);
    memcpy(q[ERR_CUR].sense, "\x05\x24\x00", 3);
    q[ERR_CHG].early = 3;
    q[READ_LONG].early = 9;
    memcpy(q[DEFECTS].sense, "\x01\x1C\x01", 3);
    memcpy(q[BUFFER].sense, "\x05\x26\x00", 3);
    const char *out = run("features");
    CHECK_CONTAINS(out, "Iomega format status: no such page\n");
    CHECK_CONTAINS(out, "Error recovery settings: no such page\n");
    CHECK_CONTAINS(out, "Error recovery settings, changeable: no such page\n");
    CHECK_CONTAINS(out, "Read with ECC (READ LONG): supported, but refused this request (sense 5/24/00)\n");
    CHECK_CONTAINS(out, "Defect list: drive reports a recovered error (sense 1/1C/01)\n");
    CHECK_CONTAINS(out, "Drive memory (READ BUFFER): supported, but refused this request (sense 5/26/00)\n");
    CHECK_CONTAINS(out, "\nok\n");
    check_all_asked_once();
    CHECK(fake_zip_resets() == 1);
    check_released();
}

/* A drive may send data and still report a problem. */
static void test_data_with_sense_is_shown(void) {
    setup();
    reply(DEFECTS, "\x00\x1D\x01\x90", 4);
    memcpy(q[DEFECTS].sense, "\x01\x1C\x01", 3);
    q[DEFECTS].data_and_sense = true;
    reply(BUFFER, "\x09\x00\x02\x00", 4);
    memcpy(q[BUFFER].sense, "\x04\x44\x00", 3);
    q[BUFFER].data_and_sense = true;
    const char *out = run("features");
    CHECK_CONTAINS(out, "Defect list: 4 bytes\n"
                        "  0000  00 1D 01 90                                      ....\n"
                        "  defect list: 400 bytes\n"
                        "  drive reports a recovered error (sense 1/1C/01)\n");
    CHECK_CONTAINS(out, "Drive memory (READ BUFFER): 4 bytes\n"
                        "  0000  09 00 02 00                                      ....\n"
                        "  drive reports a drive hardware error (sense 4/44/00)\n");
    CHECK_LACKS(out, "  memory:");
    check_released();
}

static void test_disk_must_still_be_ready_at_the_end(void) {
    setup();
    q[N - 1].then_no_disk = true;
    CHECK_CONTAINS(run("features"), "error: no disk in the drive\n");
    check_all_asked_once();
    check_released();
}

static void test_timeout_is_no_answer(void) {
    setup();
    reply(DEFECTS, "\x00\x1D\x01\x90", 4);
    fake_zip.stop = true;
    fake_zip.stop_op = 0x37;
    fake_zip.stop_phase = ZIP_DATA;
    CHECK_CONTAINS(run("features"), "Defect list: no answer\nerror: stopped at data: timeout, status 0x40\n");
    check_released();
}

static void test_disabled_timers(void) {
    uint8_t d[18];
    setup();
    memcpy(d, IOMEGA_PAGE, 18);
    d[15] = d[16] = 0;
    reply(IOM_CUR, d, 18);
    CHECK_CONTAINS(run("features"), "\n  spin down after: never\n  park timer: never\n");
    check_released();
}

static void test_disk_status(void) {
    setup();
    reply(STATUS, DISK_STATUS_EXAMPLE, 63);
    const char *out = run("features");
    CHECK_CONTAINS(out, "Iomega disk status: 63 bytes\n"
                        "  0000  02 3D 00 02 00 00 02 FF FF 00 00 02 00 00 75 00  .=............u.\n");
    CHECK_CONTAINS(out, "\n  0030  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00     ...............\n");
    CHECK_CONTAINS(out, "\n  spare sectors left: side 0 117 of 126, side 1 126 of 126\n"
                        "  bad sectors replaced: side 0 9, side 1 0\n"
                        "  protection: none\n");
    check_released();
}

static void test_disk_status_old_form(void) {
    setup();
    uint8_t d[20];
    memcpy(d, DISK_STATUS_EXAMPLE + 2, sizeof d);
    d[19] = 0x32; /* only the low four bits count */
    reply(STATUS, d, sizeof d);
    CHECK_CONTAINS(run("features"), "  spare sectors left: side 0 117 of 126, side 1 126 of 126\n"
                                    "  bad sectors replaced: side 0 9, side 1 0\n"
                                    "  protection: code 2\n");
    check_released();
}

static void test_unexpected_disk_status_is_only_dumped(void) {
    for (int c = 0; c < 4; c++) {
        setup();
        uint8_t d[63];
        memcpy(d, DISK_STATUS_EXAMPLE, 63);
        size_t n = 63;
        if (c == 0) d[8] = 0xFE;  /* last block differs from READ CAPACITY */
        if (c == 1) d[11] = 0x04; /* block size */
        if (c == 2) n = 21;       /* one byte short */
        if (c == 3) n = 1;
        reply(STATUS, d, n);
        CHECK_CONTAINS(run("features"), "Iomega disk status: ");
        CHECK_CONTAINS(fake_io_output(), "\n  0000  02 ");
        CHECK_LACKS(fake_io_output(), "spare sectors");
        CHECK_CONTAINS(fake_io_output(), "\nok\n");
        check_released();
    }
}

static void test_settings(void) {
    uint8_t chg[20];
    setup();
    reply(ERR_CUR, ERROR_PAGE, 20);
    memcpy(chg, ERROR_PAGE, 20);
    chg[14] = 0x60; /* ARRE and TB */
    chg[15] = 0x00;
    reply(ERR_CHG, chg, 20);
    reply(IOM_CUR, IOMEGA_PAGE, 18);
    memcpy(chg, IOMEGA_PAGE, 18);
    memcpy(chg + 14, "\xFE\xFF\xFF\x0F", 4);
    reply(IOM_CHG, chg, 18);
    const char *out = run("features");
    CHECK_CONTAINS(out, "\n  replace weak blocks when reading (ARRE): on\n"
                        "  return bad data anyway (TB): off\n"
                        "  read retries: 22\n");
    CHECK_CONTAINS(out, "\n  replace weak blocks when reading (ARRE): can be changed\n"
                        "  return bad data anyway (TB): can be changed\n"
                        "  read retries: fixed\n");
    CHECK_CONTAINS(out, "\n  flags: 5C\n  maximum read retries: 15\n  spin down after: 15 min\n  park timer: 255\n");
    CHECK_CONTAINS(out, "\n  flags that can be changed: FE\n  maximum read retries: can be changed\n"
                        "  spin down after: can be changed\n  park timer: can be changed\n");
    check_released();
}

static void test_page_list(void) {
    static const uint8_t ALL[] = {0x11, 0, 0, 0, 0x01, 0x02, 0xC0, 5, 0x82, 0x02, 0, 0, 0x2F, 0x04, 0x5C, 15, 255, 15};
    setup();
    reply(ALL_PAGES, ALL, sizeof ALL);
    CHECK_CONTAINS(run("features"), "\n  pages: 01 02 2F\n");
    check_released();
}

static void test_numbers(void) {
    setup();
    reply(DEFECTS, "\x00\x1D\x01\x90", 4);
    reply(BUFFER, "\x09\x00\x02\x00", 4);
    reply(READ_LONG, "", 0);
    reply(LOGS, "\x00\x00\x00\x01\x00", 5);
    const char *out = run("features");
    CHECK_CONTAINS(out, "\n  defect list: 400 bytes\n");
    CHECK_CONTAINS(out, "\n  memory: 512 bytes\n");
    CHECK_CONTAINS(out, "Read with ECC (READ LONG): supported\n");
    CHECK_CONTAINS(out, "Log pages: 5 bytes\n  0000  00 00 00 01 00                                   .....\n");
    check_released();
}

/* Every reply cut at every length, and lengths that lie (run under ASan). */
static void test_broken_replies(void) {
    static const uint8_t LIES[][20] = {
        {0xFF, 0, 0, 0xFF, 0x01, 0x06},
        {0x13, 0, 0, 8, 0, 0, 0, 0, 0, 0, 2, 0, 0x01, 0xFF, 0xC0, 0x16},
        {0x13, 0, 0, 8, 0, 0, 0, 0, 0, 0, 2, 0, 0x01, 0x00, 0x01, 0x00},
        {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
        {0},
    };
    for (size_t n = 1; n <= 20; n++) {
        for (int l = -1; l < 5; l++) {
            setup();
            for (int i = 0; i < N; i++)
                reply(i, l >= 0 ? LIES[l] : (i == IOM_CUR || i == IOM_CHG) ? IOMEGA_PAGE : ERROR_PAGE,
                      i == DEFECTS || i == BUFFER ? (n < 4 ? n : 4) : (l < 0 && n > 18 ? 18 : n));
            reply(READ_LONG, "", 0); /* asked for no data */
            CHECK_CONTAINS(run("features"), "\nok\n");
            if (l < 0 && n < 20) CHECK_LACKS(fake_io_output(), "ARRE"); /* page not complete */
            if (l < 0 && n < 18) CHECK_LACKS(fake_io_output(), "spin down");
            if (l == 1) CHECK_LACKS(fake_io_output(), "ARRE"); /* page longer than the reply */
            check_released();
        }
    }
}

static void test_unrequested_data_ends_the_run(void) {
    setup();
    reply(READ_LONG, "x", 1);
    CHECK_CONTAINS(run("features"), "Read with ECC (READ LONG): sent more data than asked for\n"
                                    "error: stopped at data: too much data, status 0xD0\n");
    CHECK(q[LOGS].hits == 1); /* READ LONG comes last, so nothing is lost */
    check_released();
}

static void test_link_error_ends_the_run(void) {
    setup();
    reply(ERR_CUR, ERROR_PAGE, 20);
    fake_zip.stop = fake_zip.wrong_phase = true;
    fake_zip.stop_op = 0x1A;
    fake_zip.stop_phase = ZIP_DATA;
    fake_zip.stop_after = 5;
    CHECK_CONTAINS(run("features"), "error: stopped at data: unexpected phase, status 0xC0\n");
    CHECK(q[ERR_CUR].hits == 1 && q[ERR_CHG].hits == 0);
    check_released();
    fake_zip.stop = false;
    CHECK_CONTAINS(run("disk"), "Disk: ready\n");
    check_released();
}

static uint64_t key_at;
static void key_later(const fake_call_t *c) {
    if (key_at && fake_now() >= key_at) {
        key_at = 0;
        fake_io_push("x");
    }
    fake_zip_on_op(c);
}

static void test_key_cancels(void) {
    setup();
    reply(STATUS, DISK_STATUS_EXAMPLE, 63);
    fake_zip.stop = true;
    fake_zip.stop_op = 0x06;
    fake_zip.stop_phase = ZIP_DATA;
    key_at = fake_now() + 1000000;
    fake_on_op = key_later;
    CHECK_CONTAINS(run("features"), "Iomega disk status: stopped\nerror: cancelled\n");
    CHECK(q[FORMAT].hits == 0);
    check_released();
}

static void test_needs_a_working_disk(void) {
    setup();
    fake_zip.no_disk = true;
    CHECK_CONTAINS(run("features"), "error: no disk in the drive\n");
    for (int i = 0; i < N; i++) CHECK(q[i].hits == 0);
    check_released();
}

static void test_arguments(void) {
    setup();
    CHECK_CONTAINS(run("features x"), "error: the only argument is 'force'");
    CHECK(fake_zip_selects() == 0);
    CHECK_CONTAINS(run("help"), "  features [force]");
}

int main(void) {
    RUN(test_nothing_supported);
    RUN(test_refusals_are_told_apart);
    RUN(test_data_with_sense_is_shown);
    RUN(test_disk_must_still_be_ready_at_the_end);
    RUN(test_timeout_is_no_answer);
    RUN(test_disabled_timers);
    RUN(test_disk_status);
    RUN(test_disk_status_old_form);
    RUN(test_unexpected_disk_status_is_only_dumped);
    RUN(test_settings);
    RUN(test_page_list);
    RUN(test_numbers);
    RUN(test_broken_replies);
    RUN(test_unrequested_data_ends_the_run);
    RUN(test_link_error_ends_the_run);
    RUN(test_key_cancels);
    RUN(test_needs_a_working_disk);
    RUN(test_arguments);
    return test_report();
}
