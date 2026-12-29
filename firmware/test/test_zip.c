#include "bus.h"
#include "board.h"
#include "console.h"
#include "fake_board.h"
#include "fake_io.h"
#include "fake_zip.h"
#include "leds.h"
#include "test.h"

int test_failures;

static void bare_board(void) {
    fake_reset(1);
    fake_io_reset();
    fake_io_set_idle_limit(1000000); /* no automatic ESC during long waits */
    leds_init();
    bus_init();
    console_init();
}

static void setup(void) {
    bare_board();
    fake_zip_attach(ZIP_PPA);
}

static const char *run(const char *cmd) {
    char line[64];
    snprintf(line, sizeof line, "%s", cmd);
    fake_io_clear_output();
    console_exec(line);
    return fake_io_output();
}

static void check_safe(void) {
    CHECK(!fake_u1_enabled() && fake_u23_enabled());
    CHECK(!bus_data_is_out() && bus_ctrl_get() == 0x0F);
    CHECK(!bus_faulted() && fake_fights == 0);
}

static void check_released(void) {
    check_safe();
    if (fake_zip_errors()) fprintf(stderr, "    fake_zip: %s\n", fake_zip_last_error());
    CHECK(fake_zip_errors() == 0 && !fake_zip_connected() && !fake_zip_selected());
}

#define GOOD "PPA interface: found\n" \
             "Drive: SCSI ID 6\n" \
             "Vendor: IOMEGA   Product: ZIP 100   Version: D.09\n" \
             "ok\n"

static bool read_led_seen;
static void watch_read_led(const fake_call_t *c) {
    if (c->op == FAKE_PUT && (c->mask & c->value & (1u << PIN_LED_READ))) read_led_seen = true;
    fake_zip_on_op(c);
}

static void test_success_output(void) {
    setup();
    read_led_seen = false;
    fake_on_op = watch_read_led;
    CHECK(strcmp(run("zip"), GOOD) == 0);
    CHECK(read_led_seen);
    check_released();
    CHECK(strcmp(run("zip"), GOOD) == 0); /* repeatable */
    check_released();
}

static void test_other_scsi_id(void) {
    setup();
    fake_zip.id = 2;
    CHECK_CONTAINS(run("zip"), "Drive: SCSI ID 2\n");
    check_released();
}

static void test_found_on_second_round(void) {
    setup();
    fake_zip.deaf_selects = 1;
    CHECK(strcmp(run("zip"), GOOD) == 0);
    CHECK(fake_zip_selects() == 8); /* 7 IDs, then ID 6 again */
    check_released();
}

static void test_no_drive_selected(void) {
    setup();
    fake_zip.deaf_selects = 1000;
    CHECK_CONTAINS(run("zip"), "error: PPA interface found, but no drive selected (status 0x");
    CHECK(fake_zip_selects() == 21); /* 3 rounds of 7 */
    check_released();
}

static void test_nothing_attached(void) {
    bare_board();
    CHECK_CONTAINS(run("zip"), "error: no drive answered; check its power and that it is in the port marked "
                               "\"zip\" (status 0x78)\n");
    CHECK_LACKS(fake_io_output(), "found");
    check_safe();
}

static void test_imm_drive(void) {
    bare_board();
    fake_zip_attach(ZIP_IMM);
    CHECK_CONTAINS(run("zip"), "error: newer IMM drive found; this firmware can't talk to it yet\n");
    CHECK(fake_zip_errors() == 0 && !fake_zip_connected());
    check_safe();
}

static void stop_at(fake_zip_phase_t phase, int after, bool wrong) {
    setup();
    fake_zip.stop = true;
    fake_zip.stop_phase = phase;
    fake_zip.stop_after = after;
    fake_zip.wrong_phase = wrong;
}

static void test_timeout_message(void) {
    stop_at(ZIP_COMMAND, 2, false);
    CHECK_CONTAINS(run("zip"), "error: stopped at command: timeout, status 0x40\n");
    CHECK(fake_zip_selects() == 1); /* no search past the ID that answered */
    check_released();
}

static void test_wrong_phase_message(void) {
    stop_at(ZIP_DATA, 5, true);
    CHECK_CONTAINS(run("zip"), "error: stopped at data: unexpected phase, status 0xC0\n");
    check_released();
}

static void test_too_much_data_message(void) {
    setup();
    fake_zip.reply_len = 40;
    CHECK_CONTAINS(run("zip"), "error: stopped at data: too much data, status 0xD0\n");
    check_released();
}

static void test_scsi_status_message(void) {
    setup();
    fake_zip.scsi_status = 0x02;
    fake_zip.reply_len = 0;
    CHECK_CONTAINS(run("zip"), "error: drive refused INQUIRY (SCSI status 0x02)\n");
    check_released();
}

static void test_reserved_scsi_status_bits_ignored(void) {
    setup();
    fake_zip.scsi_status = 0xC1;
    CHECK(strcmp(run("zip"), GOOD) == 0);
    check_released();
}

static void test_short_reply_message(void) {
    setup();
    fake_zip.reply_len = 20;
    CHECK_CONTAINS(run("zip"), "error: short reply: 20 of 36 bytes\n");
    check_released();
}

static void test_unprintable_bytes_shown_as_dots(void) {
    setup();
    fake_zip.reply[9] = 0x1B;
    fake_zip.reply[34] = 0xFF;
    CHECK_CONTAINS(run("zip"), "Vendor: I.MEGA   Product: ZIP 100   Version: D..9\n");
    CHECK_LACKS(fake_io_output(), "\x1B");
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

static void test_key_cancels_mid_command_and_next_run_works(void) {
    stop_at(ZIP_DATA, 3, false);
    key_at = fake_now() + 100000;
    fake_on_op = key_later;
    CHECK_CONTAINS(run("zip"), "error: cancelled\n");
    CHECK(fake_zip_selects() == 1 && fake_zip_resets() == 2); /* the probe's, then recovery */
    check_released();
    fake_zip.stop = false;
    CHECK(strcmp(run("zip"), GOOD) == 0);
    check_released();
}

static void test_key_cancels_the_pause_between_rounds(void) {
    setup();
    fake_zip.deaf_selects = 1000;
    fake_io_set_idle_limit(20); /* ESC after 20 empty polls: during the first pause */
    CHECK_CONTAINS(run("zip"), "error: cancelled\n");
    CHECK(fake_zip_selects() == 7);
    check_released();
}

static uint64_t unplug_at;
static void unplug_later(const fake_call_t *c) {
    if (fake_now() >= unplug_at) fake_io_set_connected(false);
    fake_zip_on_op(c);
}

static void test_usb_disconnect_cancels(void) {
    stop_at(ZIP_DATA, 3, false);
    unplug_at = fake_now() + 100000;
    fake_on_op = unplug_later;
    uint64_t t0 = fake_now();
    run("zip");
    CHECK(fake_now() - t0 < 200000);
    check_released();
}

static void test_refused_with_jumper(void) {
    bare_board();
    fake_jumper(1, 6);
    const char *out = run("zip");
    CHECK_CONTAINS(out, "error: control -> data link seen: /STROBE (pin 1) -> D4 (pin 6)");
    CHECK_CONTAINS(out, "or add 'force' if none are fitted");
    CHECK(!fake_data_driven);
    check_safe();
}

static void test_force_skips_jumper_check(void) {
    bare_board();
    fake_jumper(1, 6);
    CHECK_CONTAINS(run("zip force"), "force: jumper check skipped\n");
    CHECK_CONTAINS(fake_io_output(), "error: no drive answered");
    check_safe();
}

static void test_bad_arguments(void) {
    setup();
    CHECK_CONTAINS(run("zip 6"), "error: the only argument is 'force'\nusage: zip [force]");
    CHECK_CONTAINS(run("zip force force"), "error: ");
    CHECK(fake_zip_selects() == 0);
}

static void test_refused_after_fault(void) {
    setup();
    bus_fault("test");
    CHECK_CONTAINS(run("zip"), "error: fault (test)");
    CHECK(!fake_data_driven);
}

static void test_help_and_version(void) {
    setup();
    CHECK_CONTAINS(run("help"), "  zip [force]");
    CHECK_CONTAINS(run("info"), "zipbridge bring-up 0.6,");
}

/* ---- disk and read ---- */

#define DISK_GOOD "Disk: ready\nSize: 196608 blocks of 512 bytes (100 MB)\nok\n"

static void test_disk_ready(void) {
    setup();
    CHECK(strcmp(run("disk"), DISK_GOOD) == 0); /* the reset's unit attention is not shown */
    check_released();
    CHECK(strcmp(run("disk"), DISK_GOOD) == 0);
    check_released();
}

static void test_no_disk(void) {
    setup();
    fake_zip.no_disk = true;
    CHECK_CONTAINS(run("disk"), "error: no disk in the drive\n");
    CHECK_CONTAINS(run("read 0"), "error: no disk in the drive\n");
    CHECK(fake_zip_reads() == 0);
    check_released();
}

static void test_waits_for_spin_up(void) {
    setup();
    fake_zip.spun_up_at = fake_now() + 2000000;
    fake_zip.busy_answers = 2;
    CHECK(strcmp(run("disk"), "waiting for the disk to spin up\n" DISK_GOOD) == 0);
    check_released();
}

static void test_never_spins_up(void) {
    setup();
    fake_zip.spun_up_at = UINT64_MAX;
    uint64_t t0 = fake_now();
    CHECK_CONTAINS(run("disk"), "error: the disk is still spinning up; try again\n");
    CHECK(fake_now() - t0 > 14000000 && fake_now() - t0 < 17000000);
    check_released();
}

static void test_always_busy(void) {
    setup();
    fake_zip.busy_answers = 100000;
    CHECK_CONTAINS(run("disk"), "error: SCSI status 0x08\n");
    check_released();
}

static void test_other_sense_from_ready(void) {
    setup();
    memcpy(fake_zip.ready_sense, "\x02\x04\x02", 3);
    CHECK_CONTAINS(run("disk"), "error: drive reports not ready (sense 2/04/02)\n");
    check_released();
}

static void test_key_cancels_spin_up_wait(void) {
    setup();
    fake_zip.spun_up_at = UINT64_MAX;
    key_at = fake_now() + 3000000;
    fake_on_op = key_later;
    uint64_t t0 = fake_now();
    CHECK_CONTAINS(run("disk"), "error: cancelled\n");
    CHECK(fake_now() - t0 < 3100000);
    check_released();
}

static void check_dump(uint32_t block) {
    char want[120], *p = want;
    for (int off = 0; off < 512; off += 0x1F0) { /* first and last line */
        p = want + snprintf(want, sizeof want, "\n%04X ", (unsigned)off);
        for (int i = 0; i < 16; i++) p += snprintf(p, (size_t)(want + sizeof want - p), " %02X", fake_zip_disk_byte(block, off + i));
        p += snprintf(p, (size_t)(want + sizeof want - p), "  ");
        for (int i = 0; i < 16; i++) {
            uint8_t b = fake_zip_disk_byte(block, off + i);
            *p++ = b >= 0x20 && b <= 0x7E ? (char)b : '.';
        }
        strcpy(p, "\n");
        CHECK_CONTAINS(fake_io_output(), want);
    }
}

static void test_read_block(void) {
    static const uint32_t BLOCKS[] = {0, 1, 65536 + 258, 196607};
    setup();
    for (int i = 0; i < 4; i++) {
        char cmd[32], head[48];
        snprintf(cmd, sizeof cmd, "read %u", (unsigned)BLOCKS[i]);
        snprintf(head, sizeof head, "Block %u of 196608\n0000  ", (unsigned)BLOCKS[i]);
        CHECK(strncmp(run(cmd), head, strlen(head)) == 0);
        check_dump(BLOCKS[i]);
        CHECK_CONTAINS(fake_io_output(), "\nboth reads match\nok\n");
        int lines = 0;
        for (const char *s = fake_io_output(); *s; s++) lines += *s == '\n';
        CHECK(lines == 1 + 32 + 2);
        check_released();
    }
    CHECK(fake_zip_reads() == 8);
}

static void test_read_past_end(void) {
    setup();
    CHECK_CONTAINS(run("read 196608"), "error: block 196608 is past the end (last block is 196607)\n");
    CHECK(fake_zip_reads() == 0);
    check_released();
}

static void test_reads_differ(void) {
    setup();
    fake_zip.corrupt_read = 2;
    CHECK_CONTAINS(run("read 0"), "error: the two reads differ, first at byte 300; check the connection\n");
    CHECK_LACKS(fake_io_output(), "0000  ");
    check_released();
}

static void test_read_error(void) {
    setup();
    memcpy(fake_zip.read_sense, "\x03\x11\x00", 3);
    CHECK_CONTAINS(run("read 7"), "error: drive reports a disk read error (sense 3/11/00)\n");
    CHECK_LACKS(fake_io_output(), "0000  ");
    check_released();
}

static void test_short_block(void) {
    setup();
    fake_zip.read_len = 100;
    CHECK_CONTAINS(run("read 7"), "error: short reply: 100 of 512 bytes\n");
    check_released();
}

static void test_other_block_size(void) {
    setup();
    fake_zip.block_size = 2048;
    CHECK_CONTAINS(run("disk"), "Size: 196608 blocks of 2048 bytes (402 MB)\n");
    CHECK_CONTAINS(run("read 0"), "error: unsupported block size: 2048 bytes\n");
    CHECK(fake_zip_reads() == 0);
    check_released();
}

static void test_read_stops_mid_block_then_works(void) {
    stop_at(ZIP_DATA, 200, true);
    fake_zip.stop_op = 0x28;
    CHECK_CONTAINS(run("read 0"), "error: stopped at data: unexpected phase, status 0xC0\n");
    CHECK(fake_zip_reads() == 1);
    check_released();
    fake_zip.stop = false;
    CHECK_CONTAINS(run("read 0"), "both reads match");
    check_released();
}

static void test_key_cancels_mid_read_then_works(void) {
    stop_at(ZIP_DATA, 200, false);
    fake_zip.stop_op = 0x28;
    key_at = fake_now() + 1000000;
    fake_on_op = key_later;
    CHECK_CONTAINS(run("read 0"), "error: cancelled\n");
    CHECK(fake_zip_reads() == 1);
    check_released();
    fake_zip.stop = false;
    CHECK(strcmp(run("disk"), DISK_GOOD) == 0);
    check_released();
}

static void test_eject(void) {
    setup();
    CHECK(strcmp(run("eject"), "Disk: ejected\nok\n") == 0);
    CHECK(fake_zip.no_disk && fake_zip_ejects() >= 1);
    check_released();
    CHECK_CONTAINS(run("disk"), "error: no disk in the drive\n");
}

static void test_eject_without_a_disk(void) {
    setup();
    fake_zip.no_disk = true;
    CHECK_CONTAINS(run("eject"), "error: no disk in the drive\n");
    check_released();
}

static void test_eject_jammed(void) {
    setup();
    fake_zip.jammed = true;
    CHECK_CONTAINS(run("eject"), "error: the drive accepted the eject, but the disk is still in\n");
    check_released();
}

static void test_eject_cancelled(void) {
    setup();
    fake_zip.spun_up_at = UINT64_MAX;
    key_at = fake_now() + 1000000;
    fake_on_op = key_later;
    CHECK_CONTAINS(run("eject"), "error: cancelled\n");
    CHECK(!fake_zip.no_disk);
    check_released();
}

static void test_eject_arguments(void) {
    setup();
    CHECK_CONTAINS(run("eject now"), "error: the only argument is 'force'");
    CHECK(fake_zip_selects() == 0);
}

static void test_only_eject_ejects(void) {
    setup();
    run("zip");
    run("disk");
    run("read 0");
    CHECK(fake_zip_ejects() == 0 && !fake_zip.no_disk);
}

static void test_drive_stops_answering_selection(void) {
    setup();
    fake_zip.deaf_after = 1; /* INQUIRY only */
    CHECK_CONTAINS(run("disk"), "error: stopped at select: no answer, status 0x");
    CHECK(fake_zip_selects() == 2);
    check_released();
}

static void test_disk_and_read_without_a_drive(void) {
    bare_board();
    CHECK_CONTAINS(run("disk"), "error: no drive answered");
    CHECK_CONTAINS(run("read 0"), "error: no drive answered");
    fake_jumper(1, 6);
    CHECK_CONTAINS(run("disk"), "error: control -> data link seen");
    CHECK_CONTAINS(run("read 0"), "error: control -> data link seen");
    CHECK_CONTAINS(run("disk force"), "force: jumper check skipped\n");
    CHECK_CONTAINS(run("read 0 force"), "force: jumper check skipped\n");
    check_safe();
}

static void test_disk_and_read_arguments(void) {
    setup();
    CHECK_CONTAINS(run("disk 1"), "error: the only argument is 'force'");
    CHECK_CONTAINS(run("read"), "error: missing block number");
    CHECK_CONTAINS(run("read x"), "error: block must be a decimal number");
    CHECK_CONTAINS(run("read -1"), "error: block must be a decimal number");
    CHECK_CONTAINS(run("read 4294967296"), "error: block must be a decimal number");
    CHECK_CONTAINS(run("read 0 1"), "error: after the block only 'force' is allowed");
    CHECK(fake_zip_selects() == 0);
}

int main(void) {
    RUN(test_success_output);
    RUN(test_other_scsi_id);
    RUN(test_found_on_second_round);
    RUN(test_no_drive_selected);
    RUN(test_nothing_attached);
    RUN(test_imm_drive);
    RUN(test_timeout_message);
    RUN(test_wrong_phase_message);
    RUN(test_too_much_data_message);
    RUN(test_scsi_status_message);
    RUN(test_reserved_scsi_status_bits_ignored);
    RUN(test_short_reply_message);
    RUN(test_unprintable_bytes_shown_as_dots);
    RUN(test_key_cancels_mid_command_and_next_run_works);
    RUN(test_key_cancels_the_pause_between_rounds);
    RUN(test_usb_disconnect_cancels);
    RUN(test_refused_with_jumper);
    RUN(test_force_skips_jumper_check);
    RUN(test_bad_arguments);
    RUN(test_refused_after_fault);
    RUN(test_help_and_version);
    RUN(test_disk_ready);
    RUN(test_no_disk);
    RUN(test_waits_for_spin_up);
    RUN(test_never_spins_up);
    RUN(test_always_busy);
    RUN(test_other_sense_from_ready);
    RUN(test_key_cancels_spin_up_wait);
    RUN(test_read_block);
    RUN(test_read_past_end);
    RUN(test_reads_differ);
    RUN(test_read_error);
    RUN(test_short_block);
    RUN(test_other_block_size);
    RUN(test_read_stops_mid_block_then_works);
    RUN(test_key_cancels_mid_read_then_works);
    RUN(test_eject);
    RUN(test_eject_without_a_disk);
    RUN(test_eject_jammed);
    RUN(test_eject_cancelled);
    RUN(test_eject_arguments);
    RUN(test_only_eject_ejects);
    RUN(test_drive_stops_answering_selection);
    RUN(test_disk_and_read_without_a_drive);
    RUN(test_disk_and_read_arguments);
    return test_report();
}
