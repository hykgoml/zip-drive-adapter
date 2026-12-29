#include "bus.h"
#include "disk.h"
#include "fake_board.h"
#include "fake_zip.h"
#include "test.h"

int test_failures;

static uint8_t buf[DISK_BLOCK];

static void setup(void) {
    fake_reset(1);
    ppa_set_cancel(NULL);
    bus_init();
    bus_oe_data(true);
    bus_data_dir_out(0);
    fake_zip_attach(ZIP_PPA);
}

static void check_released(void) {
    if (fake_zip_errors()) fprintf(stderr, "    fake_zip: %s\n", fake_zip_last_error());
    CHECK(fake_zip_errors() == 0 && !fake_zip_connected() && !fake_zip_selected());
    CHECK(fake_fights == 0 && !bus_faulted());
}

static bool is_sense(disk_result_t r, uint8_t key, uint8_t asc, uint8_t ascq) {
    return r.err == DISK_SENSE && r.key == key && r.asc == asc && r.ascq == ascq;
}

static void test_ready(void) {
    setup();
    CHECK(disk_test_ready(6).err == DISK_OK);
    CHECK(memcmp(fake_zip_cdb(), "\0\0\0\0\0\0", 6) == 0 && fake_zip_selects() == 1);
    check_released();
}

static void test_not_ready_gives_sense(void) {
    setup();
    fake_zip.no_disk = true;
    CHECK(is_sense(disk_test_ready(6), 2, 0x3A, 0));
    CHECK(memcmp(fake_zip_cdb(), "\x03\0\0\0\x12\0", 6) == 0);
    check_released();
}

static void test_busy_status(void) {
    setup();
    fake_zip.busy_answers = 1;
    disk_result_t r = disk_test_ready(6);
    CHECK(r.err == DISK_STATUS && r.scsi_status == 0x08);
    CHECK(fake_zip_selects() == 1); /* no sense to fetch */
    check_released();
}

static void test_capacity(void) {
    uint32_t blocks = 0, size = 0;
    setup();
    CHECK(disk_capacity(6, &blocks, &size).err == DISK_OK);
    CHECK(blocks == 196608 && size == 512);
    CHECK(memcmp(fake_zip_cdb(), "\x25\0\0\0\0\0\0\0\0\0", 10) == 0);
    check_released();
}

static void test_read(void) {
    setup();
    CHECK(disk_read_block(6, 0x2A5C3, buf).err == DISK_OK);
    CHECK(memcmp(fake_zip_cdb(), "\x28\0\x00\x02\xA5\xC3\0\0\x01\0", 10) == 0);
    int bad = 0;
    for (int i = 0; i < 512; i++) bad += buf[i] != fake_zip_disk_byte(0x2A5C3, i);
    CHECK(bad == 0);
    check_released();
}

static void test_read_many(void) {
    static uint8_t big[DISK_CHUNK * DISK_BLOCK];
    setup();
    CHECK(disk_read_blocks(6, 0x1FF, DISK_CHUNK, big).err == DISK_OK);
    CHECK(memcmp(fake_zip_cdb(), "\x28\0\0\0\x01\xFF\0\0\x40\0", 10) == 0);
    int bad = 0;
    for (uint32_t i = 0; i < sizeof big; i++) bad += big[i] != fake_zip_disk_byte(0x1FF + i / 512, (int)(i % 512));
    CHECK(bad == 0);
    CHECK(disk_read_blocks(6, 0, 0, big).err != DISK_OK && disk_read_blocks(6, 0, DISK_CHUNK + 1, big).err != DISK_OK);
    CHECK(fake_zip_reads() == 1);
    check_released();
}

static void test_read_error(void) {
    setup();
    memcpy(fake_zip.read_sense, "\x03\x11\x01", 3);
    CHECK(is_sense(disk_read_block(6, 0, buf), 3, 0x11, 1));
    check_released();
}

static void test_short_read(void) {
    setup();
    fake_zip.read_len = 511;
    disk_result_t r = disk_read_block(6, 0, buf);
    CHECK(r.err == DISK_SHORT && r.got == 511 && r.want == 512);
    check_released();
}

static void test_slow_read_is_waited_for(void) {
    setup();
    fake_zip.read_delay_us = 9000000; /* the limit is 10 s */
    CHECK(disk_read_block(6, 0, buf).err == DISK_OK);
    check_released();
}

static void test_failed_sense_is_not_shown_as_sense(void) {
    setup();
    fake_zip.no_disk = true;
    fake_zip.sense_len = 0;
    disk_result_t r = disk_test_ready(6);
    CHECK(r.err == DISK_STATUS && r.scsi_status == 0x02);
    fake_zip.sense_len = 18;
    fake_zip.sense_status = 0x08;
    r = disk_test_ready(6);
    CHECK(r.err == DISK_STATUS && r.scsi_status == 0x02);
    check_released();
}

static void test_link_error(void) {
    setup();
    disk_result_t r = disk_test_ready(3);
    CHECK(r.err == DISK_LINK && r.link == PPA_NO_TARGET);
    fake_zip.stop = true; /* also when the sense fetch fails */
    fake_zip.no_disk = true;
    fake_zip.stop_op = 0x03;
    fake_zip.stop_phase = ZIP_DATA;
    r = disk_test_ready(6);
    CHECK(r.err == DISK_LINK && r.link == PPA_TIMEOUT);
    check_released();
}

int main(void) {
    RUN(test_ready);
    RUN(test_not_ready_gives_sense);
    RUN(test_busy_status);
    RUN(test_capacity);
    RUN(test_read);
    RUN(test_read_many);
    RUN(test_read_error);
    RUN(test_short_read);
    RUN(test_slow_read_is_waited_for);
    RUN(test_failed_sense_is_not_shown_as_sense);
    RUN(test_link_error);
    return test_report();
}
