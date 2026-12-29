#include <stdlib.h>

#include "board.h"
#include "bus.h"
#include "fake_board.h"
#include "fake_zip.h"
#include "ppa.h"
#include "ppa_port.h"
#include "test.h"

int test_failures;

static const uint8_t INQUIRY[6] = {0x12, 0, 0, 0, 36, 0};
static uint8_t buf[36];
static size_t got;
static uint8_t scsi;

static void bare_board(void) {
    fake_reset(1);
    ppa_set_cancel(NULL);
    bus_init();
    bus_oe_data(true);
    bus_data_dir_out(0);
}

static void setup(void) {
    bare_board();
    fake_zip_attach(ZIP_PPA);
}

static ppa_err_t inquiry(uint8_t id) {
    memset(buf, 0xEE, sizeof buf);
    got = 999;
    scsi = 0xFF;
    return ppa_command(id, INQUIRY, sizeof INQUIRY, 1000, buf, sizeof buf, &got, &scsi);
}

static void check_released(void) {
    CHECK(!fake_zip_connected());
    CHECK(!fake_zip_selected());
    if (fake_zip_errors()) fprintf(stderr, "    fake_zip: %s\n", fake_zip_last_error());
    CHECK(fake_zip_errors() == 0);
    CHECK(fake_fights == 0);
    CHECK(!bus_faulted());
}

static void check_good_reply(void) {
    CHECK(got == 36 && scsi == 0);
    CHECK(memcmp(buf, fake_zip.reply, 36) == 0);
}

/* The drive works normally again after whatever just happened. */
static void check_next_command_works(void) {
    fake_zip.stop = fake_zip.wrong_phase = false;
    ppa_set_cancel(NULL);
    CHECK(inquiry(6) == PPA_OK);
    check_good_reply();
    check_released();
}

static void test_probe_finds_drive_and_resets_it(void) {
    setup();
    CHECK(ppa_probe() == PPA_OK);
    CHECK(fake_zip_resets() == 1);
    check_released();
}

static void test_probe_nothing_attached(void) {
    bare_board();
    CHECK(ppa_probe() == PPA_NOT_FOUND);
    CHECK(ppa_last_status() == 0x78);
    CHECK(strcmp(ppa_last_step(), "probe") == 0);
}

static void test_probe_dead_cable(void) { /* every status line low: r = 0x80 */
    static const int PINS[] = {10, 11, 12, 13, 15};
    bare_board();
    for (int i = 0; i < 5; i++) fake_stuck(PINS[i], 0);
    CHECK(ppa_probe() == PPA_NOT_FOUND);
}

static void test_probe_does_not_reset_an_imm_drive(void) {
    bare_board();
    fake_zip_attach(ZIP_IMM);
    fake_log_clear();
    CHECK(ppa_probe() == PPA_NOT_FOUND);
    CHECK(fake_zip_errors() == 0);
    /* a reset pulse is /INIT and /SELIN low, /STROBE and /AUTOFD high */
    for (int i = 0; i < fake_log_len; i++)
        CHECK(!(fake_log[i].op == FAKE_PUT && fake_log[i].mask == CTRL_MASK &&
                fake_log[i].value == (0x3u << PIN_CTRL_BASE)));
    CHECK(!fake_log_overflow);
}

static void test_inquiry(void) {
    setup();
    CHECK(inquiry(6) == PPA_OK);
    check_good_reply();
    CHECK(memcmp(fake_zip_cdb(), INQUIRY, 6) == 0);
    CHECK(fake_zip_resets() == 0);
    check_released();
}

static void test_reply_bytes_survive_nibbles(void) {
    setup();
    for (int i = 0; i < 36; i++) fake_zip.reply[i] = (uint8_t)(i * 37 + 0x5A);
    CHECK(inquiry(6) == PPA_OK);
    check_good_reply();
    check_released();
}

static void test_two_commands_in_a_row(void) {
    setup();
    CHECK(inquiry(6) == PPA_OK);
    check_next_command_works();
    CHECK(fake_zip_resets() == 0);
}

static void test_no_target_at_id(void) {
    setup();
    CHECK(inquiry(3) == PPA_NO_TARGET);
    CHECK(strcmp(ppa_last_step(), "select") == 0);
    CHECK(got == 0);
    CHECK(fake_zip_resets() == 0);
    check_released();
    check_next_command_works();
}

static void test_short_reply_is_ok_with_count(void) {
    setup();
    fake_zip.reply_len = 20;
    CHECK(inquiry(6) == PPA_OK);
    CHECK(got == 20 && buf[19] == fake_zip.reply[19] && buf[20] == 0xEE);
    check_released();
}

static void test_scsi_status_returned(void) {
    setup();
    fake_zip.scsi_status = 0x02;
    fake_zip.reply_len = 0;
    CHECK(inquiry(6) == PPA_OK);
    CHECK(got == 0 && scsi == 0x02);
    check_released();
}

static void test_missing_message_is_ok(void) {
    setup();
    fake_zip.no_message = true;
    CHECK(inquiry(6) == PPA_OK);
    check_good_reply();
    check_released();
}

static void test_slow_drive(void) {
    setup();
    fake_zip.busy_us = 20000;
    CHECK(inquiry(6) == PPA_OK);
    check_good_reply();
    check_released();
}

static void check_failure(fake_zip_phase_t phase, int after, bool wrong, ppa_err_t want, const char *step,
                          uint8_t want_r) {
    setup();
    fake_zip.stop = true;
    fake_zip.stop_phase = phase;
    fake_zip.stop_after = after;
    fake_zip.wrong_phase = wrong;
    uint64_t t0 = fake_now();
    CHECK(inquiry(6) == want);
    CHECK(fake_now() - t0 < 3000000); /* gives up */
    CHECK(strcmp(ppa_last_step(), step) == 0);
    CHECK((ppa_last_status() & 0xF0) == want_r);
    CHECK(fake_zip_resets() == 1);
    check_released();
    check_next_command_works();
}

static void test_timeout_first_command_byte(void) { check_failure(ZIP_COMMAND, 0, false, PPA_TIMEOUT, "command", 0x40); }
static void test_timeout_mid_command(void) { check_failure(ZIP_COMMAND, 3, false, PPA_TIMEOUT, "command", 0x40); }
static void test_timeout_first_data_byte(void) { check_failure(ZIP_DATA, 0, false, PPA_TIMEOUT, "data", 0x40); }
static void test_timeout_mid_data(void) { check_failure(ZIP_DATA, 17, false, PPA_TIMEOUT, "data", 0x40); }
static void test_wrong_phase_in_command(void) { check_failure(ZIP_COMMAND, 2, true, PPA_BAD_PHASE, "command", 0xD0); }
static void test_wrong_phase_in_data(void) { check_failure(ZIP_DATA, 5, true, PPA_BAD_PHASE, "data", 0xC0); }

static void test_no_answer_after_data(void) { check_failure(ZIP_STATUS, 0, false, PPA_TIMEOUT, "status", 0x40); }

/* A real Z100P2 stops taking command bytes when it dislikes one. */
static void test_drive_ends_the_command_early(void) {
    static const uint8_t CDB[10] = {0x3E, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    for (int k = 1; k <= 10; k++) {
        static fake_query_t q;
        memset(&q, 0, sizeof q);
        memcpy(q.cdb, CDB, sizeof CDB);
        q.early = k;
        setup();
        fake_zip.queries = &q;
        fake_zip.n_queries = 1;
        CHECK(ppa_command(6, CDB, sizeof CDB, 1000, buf, sizeof buf, &got, &scsi) == PPA_OK);
        CHECK(got == 0 && scsi == 0x02 && q.hits == 1 && fake_zip_resets() == 0);
        check_released();
        check_next_command_works();
    }
}

/* Ending early with GOOD makes no sense: the command was never complete. */
static void test_early_good_is_an_error(void) {
    static fake_query_t q;
    static const uint8_t CDB[10] = {0x3E, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    memset(&q, 0, sizeof q);
    memcpy(q.cdb, CDB, sizeof CDB);
    q.early = 6;
    q.early_good = true;
    setup();
    fake_zip.queries = &q;
    fake_zip.n_queries = 1;
    CHECK(ppa_command(6, CDB, sizeof CDB, 1000, buf, sizeof buf, &got, &scsi) == PPA_BAD_PHASE);
    CHECK(strcmp(ppa_last_step(), "command") == 0 && fake_zip_resets() == 1);
    check_released();
    check_next_command_works();
}

static void test_status_before_the_command(void) {
    setup();
    fake_zip.stop = fake_zip.wrong_phase = true;
    fake_zip.wrong_bits = 0xF0;
    fake_zip.stop_phase = ZIP_COMMAND;
    CHECK(inquiry(6) == PPA_BAD_PHASE);
    CHECK(fake_zip_resets() == 1);
    check_released();
    check_next_command_works();
}

static ppa_err_t slow_read(uint32_t timeout_ms) {
    static const uint8_t READ[10] = {0x28, 0, 0, 0, 0, 5, 0, 0, 1, 0};
    static uint8_t block[512];
    setup();
    fake_zip.read_delay_us = 1500000;
    ppa_err_t err = ppa_command(6, READ, sizeof READ, timeout_ms, block, sizeof block, &got, &scsi);
    CHECK(err != PPA_OK || (got == 512 && scsi == 0 && block[7] == fake_zip_disk_byte(5, 7)));
    check_released();
    return err;
}

static void test_reply_within_a_longer_limit(void) { CHECK(slow_read(3000) == PPA_OK); }

static void test_limit_is_measured_by_the_clock(void) {
    CHECK(slow_read(500) == PPA_TIMEOUT);
    CHECK(fake_now() < 600000);
}

static void test_too_much_data(void) {
    setup();
    fake_zip.reply_len = 40;
    CHECK(inquiry(6) == PPA_OVERRUN);
    CHECK(got == 36 && strcmp(ppa_last_step(), "data") == 0);
    CHECK(fake_zip_resets() == 1);
    check_released();
    fake_zip.reply_len = 36;
    check_next_command_works();
}

static uint64_t cancel_at, last_poll, worst_gap;
static bool cancel(void) {
    uint64_t n = fake_now();
    if (n - last_poll > worst_gap) worst_gap = n - last_poll;
    last_poll = n;
    return n >= cancel_at;
}

static void test_cancel_during_wait(void) {
    setup();
    fake_zip.stop = true;
    fake_zip.stop_phase = ZIP_DATA;
    fake_zip.stop_after = 4;
    last_poll = fake_now();
    worst_gap = 0;
    cancel_at = fake_now() + 300000;
    ppa_set_cancel(cancel);
    CHECK(inquiry(6) == PPA_CANCELLED);
    CHECK(fake_now() < cancel_at + 20000);
    CHECK(worst_gap <= 10000);
    CHECK(fake_zip_resets() == 1);
    check_released();
    check_next_command_works();
}

static void test_cancel_before_start(void) {
    setup();
    cancel_at = 0;
    ppa_set_cancel(cancel);
    CHECK(inquiry(6) == PPA_CANCELLED);
    CHECK(fake_zip_selects() == 0 && fake_zip_resets() == 0);
    check_released();
    check_next_command_works();
}

/* A drive left mid-command (USB pulled) is freed by the next probe. */
static void test_probe_frees_a_stuck_drive(void) {
    setup();
    CHECK(inquiry(6) == PPA_OK);
    static const uint8_t PULSE[] = {0x4, 0x6, 0x4, 0xC}, KEY[] = {0x00, 0x3C, 0x20, 0x8F};
    for (int i = 0; i < 4; i++) {
        ppa_port_data(KEY[i]);
        for (int k = 0; k < 4; k++) ppa_port_ctrl(PULSE[k]);
    }
    ppa_port_data(0x40);
    ppa_port_ctrl(0xE);
    ppa_port_ctrl(0xC);
    ppa_port_data(0x80);
    ppa_port_ctrl(0x8);
    ppa_port_ctrl(0xC);
    CHECK(fake_zip_selected());
    CHECK(ppa_probe() == PPA_OK);
    check_released();
    check_next_command_works();
}

static void test_bus_fault_ends_the_command(void) {
    setup();
    bus_fault("test");
    CHECK(inquiry(6) == PPA_FAULT);
    CHECK(ppa_probe() == PPA_FAULT);
}

/* The 1 s timeouts make this suite slow, so ctest runs it in parts:
 * "test_ppa <part> <parts>"; no arguments = everything. */
int main(int argc, char **argv) {
    int part = argc == 3 ? atoi(argv[1]) : 0, parts = argc == 3 ? atoi(argv[2]) : 1, n = 0;
#define PART(t) do { if (n++ % parts == part) RUN(t); } while (0)
    PART(test_probe_finds_drive_and_resets_it);
    PART(test_probe_nothing_attached);
    PART(test_probe_dead_cable);
    PART(test_probe_does_not_reset_an_imm_drive);
    PART(test_inquiry);
    PART(test_reply_bytes_survive_nibbles);
    PART(test_two_commands_in_a_row);
    PART(test_no_target_at_id);
    PART(test_short_reply_is_ok_with_count);
    PART(test_scsi_status_returned);
    PART(test_missing_message_is_ok);
    PART(test_slow_drive);
    PART(test_timeout_first_command_byte);
    PART(test_timeout_mid_command);
    PART(test_timeout_first_data_byte);
    PART(test_timeout_mid_data);
    PART(test_no_answer_after_data);
    PART(test_wrong_phase_in_command);
    PART(test_wrong_phase_in_data);
    PART(test_too_much_data);
    PART(test_drive_ends_the_command_early);
    PART(test_early_good_is_an_error);
    PART(test_status_before_the_command);
    PART(test_reply_within_a_longer_limit);
    PART(test_limit_is_measured_by_the_clock);
    PART(test_cancel_during_wait);
    PART(test_cancel_before_start);
    PART(test_probe_frees_a_stuck_drive);
    PART(test_bus_fault_ends_the_command);
    return test_report();
}
