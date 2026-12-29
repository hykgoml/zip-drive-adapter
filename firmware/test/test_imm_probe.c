#include "bus.h"
#include "fake_board.h"
#include "fake_zip.h"
#include "imm_probe.h"
#include "test.h"

int test_failures;

static void setup(void) {
    fake_reset(1);
    bus_init();
    bus_oe_data(true);
    bus_data_dir_out(0);
}

static void test_imm_drive_found_and_deselected(void) {
    setup();
    fake_zip_attach(ZIP_IMM);
    CHECK(imm_probe());
    CHECK(!fake_zip_connected());
    CHECK(fake_zip_errors() == 0 && !bus_faulted());
    CHECK(imm_probe()); /* repeatable */
}

static void test_nothing_attached(void) {
    setup();
    CHECK(!imm_probe());
}

static void test_ppa_drive_is_not_imm(void) {
    setup();
    fake_zip_attach(ZIP_PPA);
    CHECK(!imm_probe());
    CHECK(!fake_zip_connected() && !fake_zip_selected() && fake_zip_errors() == 0);
}

static void test_stuck_status_lines_are_not_imm(void) {
    static const int PINS[] = {10, 11, 12, 13, 15};
    for (int lv = 0; lv < 2; lv++) {
        setup();
        for (int i = 0; i < 5; i++) fake_stuck(PINS[i], lv);
        CHECK(!imm_probe());
    }
}

int main(void) {
    RUN(test_imm_drive_found_and_deselected);
    RUN(test_nothing_attached);
    RUN(test_ppa_drive_is_not_imm);
    RUN(test_stuck_status_lines_are_not_imm);
    return test_report();
}
