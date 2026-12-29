#include "board.h"
#include "bus.h"
#include "fake_board.h"
#include "ppa_port.h"
#include "test.h"

int test_failures;

static void setup(void) {
    fake_reset(1);
    bus_init();
    bus_oe_data(true);
    bus_data_dir_out(0);
}

/* c -> levels on DB25 pins 1, 14, 16, 17, written out by hand from the spec. */
static void test_ctrl_levels(void) {
    static const struct { uint8_t c; int strobe, autofd, init, selin; } T[] = {
        {0x4, 1, 1, 1, 1}, {0x6, 1, 0, 1, 1}, {0x8, 1, 1, 0, 0},
        {0xC, 1, 1, 1, 0}, {0xD, 0, 1, 1, 0}, {0xE, 1, 0, 1, 0},
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
        setup();
        ppa_port_ctrl(T[i].c);
        CHECK(fake_cable_level(1) == T[i].strobe);
        CHECK(fake_cable_level(14) == T[i].autofd);
        CHECK(fake_cable_level(16) == T[i].init);
        CHECK(fake_cable_level(17) == T[i].selin);
        CHECK(!bus_faulted());
    }
}

/* All 32 patterns of pins 10, 11, 12, 13, 15 (/ACK BUSY PE SELECT /ERROR = bits 0-4). */
static void test_status_patterns(void) {
    static const uint8_t WANT[32] = {
        0x80, 0xC0, 0x00, 0x40, 0xA0, 0xE0, 0x20, 0x60, 0x90, 0xD0, 0x10, 0x50, 0xB0, 0xF0, 0x30, 0x70,
        0x88, 0xC8, 0x08, 0x48, 0xA8, 0xE8, 0x28, 0x68, 0x98, 0xD8, 0x18, 0x58, 0xB8, 0xF8, 0x38, 0x78,
    };
    for (unsigned p = 0; p < 32; p++) {
        setup();
        for (unsigned k = 0; k < STATUS_COUNT; k++) fake_stuck(STATUS_DB25[k], (int)((p >> k) & 1u));
        CHECK(ppa_port_status() == WANT[p]);
    }
}

static void test_status_nothing_attached(void) {
    setup();
    CHECK(ppa_port_status() == 0x78);
}

static void test_data_levels(void) {
    setup();
    ppa_port_data(0x8F);
    for (unsigned k = 0; k < DATA_COUNT; k++) CHECK(fake_cable_level(DATA_DB25[k]) == (int)((0x8Fu >> k) & 1u));
}

/* A wait of n us only guarantees n-1 on the RP2350, so 1 is not enough. */
static void test_writes_settle_at_least_1us(void) {
    setup();
    fake_log_clear();
    ppa_port_data(0x55);
    ppa_port_ctrl(0xC);
    CHECK(fake_log_len == 4);
    CHECK(fake_log[1].op == FAKE_DELAY && fake_log[1].value >= 2);
    CHECK(fake_log[3].op == FAKE_DELAY && fake_log[3].value >= 2);
}

static void test_drive_data_value_faults(void) {
    static const uint8_t BAD[] = {0x1, 0x3, 0x5, 0x7};
    for (size_t i = 0; i < sizeof BAD; i++) {
        setup();
        ppa_port_ctrl(BAD[i]);
        CHECK(bus_faulted());
        CHECK(!fake_u1_enabled() && !fake_u23_enabled());
    }
}

static void test_drive_data_value_ok_with_direction_in(void) {
    setup();
    bus_data_dir_in();
    ppa_port_ctrl(0x5);
    CHECK(!bus_faulted());
    CHECK(fake_cable_level(1) == 0 && fake_cable_level(17) == 1);
}

static const char *handler_why;
static void on_fault(const char *why) { handler_why = why; }

static void test_bus_fault_is_sticky(void) {
    setup();
    handler_why = NULL;
    bus_set_fault_handler(on_fault);
    bus_fault("first");
    bus_fault("second");
    bus_set_fault_handler(NULL);
    CHECK(bus_faulted() && strcmp(bus_fault_reason(), "first") == 0);
    CHECK(handler_why && strcmp(handler_why, "first") == 0);
    CHECK(!fake_u1_enabled() && !fake_u23_enabled());
}

int main(void) {
    RUN(test_ctrl_levels);
    RUN(test_status_patterns);
    RUN(test_status_nothing_attached);
    RUN(test_data_levels);
    RUN(test_writes_settle_at_least_1us);
    RUN(test_drive_data_value_faults);
    RUN(test_drive_data_value_ok_with_direction_in);
    RUN(test_bus_fault_is_sticky);
    return test_report();
}
