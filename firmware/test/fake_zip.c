#include "fake_zip.h"

#include <string.h>

#include "board.h"

fake_zip_cfg_t fake_zip;

typedef struct {
    fake_zip_phase_t phase;
    bool orphan;       /* disconnected mid-command: ignores strobes until reset */
    int count;         /* bytes moved in this phase */
    uint64_t ready_at;
    uint8_t cdb[6];
    uint8_t latch;     /* data at the last selection strobe */
    int errors;
} state_t;

static fake_zip_kind_t kind;
static state_t st, before_strobe;
static bool connected;
static uint8_t hist[5];       /* last distinct control values, newest last */
static uint8_t seq[4];        /* data of the last connect/disconnect pulses */
static bool seq_disc[4];
static uint8_t data_hist[6];  /* IMM: last distinct data values */
static bool imm_selected;
static uint64_t c8_since;
static uint32_t settled;     /* guaranteed us since data or control last changed */
static int resets, selects;
static uint8_t done_cdb[6];
static const char *last_error;

static void error(const char *why) {
    st.errors++;
    last_error = why;
}

static int pin(int p) { return fake_cable_level(p) == 0 ? 0 : 1; }

/* Our own decoding of the pins, on purpose separate from ppa_port.c. */
static uint8_t ctrl_now(void) {
    uint8_t c = 0;
    if (pin(1) == 0) c |= 1;  /* /STROBE low = asserted */
    if (pin(14) == 0) c |= 2; /* /AUTOFD */
    if (pin(16) == 1) c |= 4; /* INIT is not inverted */
    if (pin(17) == 0) c |= 8; /* /SELIN */
    return c;
}

static uint8_t data_now(void) {
    uint8_t v = 0;
    for (int k = 0; k < 8; k++)
        if (fake_cable_level(2 + k) == 1) v |= (uint8_t)(1u << k);
    return v;
}

static bool board_drives_data(void) {
    uint32_t oe = fake_out_enable(), out = fake_out_value();
    return fake_u1_enabled() && ((oe >> PIN_U1_DIR) & 1u) && ((out >> PIN_U1_DIR) & 1u);
}

static void show(uint8_t r) {
    fake_stuck(11, (r & 0x80) ? 0 : 1); /* BUSY is inverted */
    fake_stuck(10, (r & 0x40) ? 1 : 0);
    fake_stuck(12, (r & 0x20) ? 1 : 0);
    fake_stuck(13, (r & 0x10) ? 1 : 0);
    fake_stuck(15, (r & 0x08) ? 1 : 0);
}

static bool stopped(void) {
    return fake_zip.stop && st.phase == fake_zip.stop_phase && st.count >= fake_zip.stop_after;
}

static bool ready(void) { return fake_now() >= st.ready_at && !stopped(); }

static void enter(fake_zip_phase_t p) {
    st.phase = p;
    st.count = 0;
    st.ready_at = fake_now() + fake_zip.busy_us;
}

static uint8_t byte_to_send(void) {
    if (st.phase == ZIP_DATA) return fake_zip.reply[st.count];
    if (st.phase == ZIP_STATUS) return fake_zip.scsi_status;
    return 0; /* COMMAND COMPLETE */
}

static uint8_t phase_bits(void) {
    switch (st.phase) {
    case ZIP_COMMAND: return 0xE0;
    case ZIP_DATA: return 0xD0;
    case ZIP_STATUS:
    case ZIP_MESSAGE: return 0xF0;
    default: return 0;
    }
}

/* /AUTOFD pulse with /SELIN low: the board gives us a byte. */
static void strobe_out(uint8_t d) {
    if (st.orphan) return;
    if (st.phase == ZIP_FREE) {
        st.latch = d;
        return;
    }
    if (st.phase != ZIP_COMMAND || !ready()) {
        error("byte sent while the drive was not asking for one");
        return;
    }
    st.cdb[st.count++] = d;
    st.ready_at = fake_now() + fake_zip.busy_us;
    if (st.count == 6) {
        memcpy(done_cdb, st.cdb, 6);
        if (st.cdb[0] == 0x12 && fake_zip.reply_len > 0) enter(ZIP_DATA);
        else enter(ZIP_STATUS);
    }
}

/* Second nibble taken: one byte done. */
static void byte_taken(void) {
    if (st.orphan) return;
    if (st.phase == ZIP_FREE || st.phase == ZIP_COMMAND || !ready()) {
        error("byte read while the drive had none ready");
        return;
    }
    st.count++;
    st.ready_at = fake_now() + fake_zip.busy_us;
    if (st.phase == ZIP_DATA) {
        if ((size_t)st.count == fake_zip.reply_len) enter(ZIP_STATUS);
    } else if (st.phase == ZIP_STATUS) {
        enter(fake_zip.no_message ? ZIP_FREE : ZIP_MESSAGE);
    } else {
        enter(ZIP_FREE);
    }
}

static void pulse_done(uint8_t d, bool disc) {
    memmove(seq, seq + 1, 3);
    memmove(seq_disc, seq_disc + 1, 3 * sizeof seq_disc[0]);
    seq[3] = d;
    seq_disc[3] = disc;
    for (int i = 0; i < 4; i++)
        if (seq_disc[i] != disc) return;
    if (seq[0] != 0x00 || seq[1] != 0x3C || seq[2] != 0x20) return;
    if (!disc && seq[3] == 0x8F) connected = true;
    if (disc && seq[3] == 0x0F) {
        connected = false;
        if (st.phase != ZIP_FREE) st.orphan = true;
    }
}

static void ctrl_changed(uint8_t from, uint8_t to, uint8_t d) {
    memmove(hist, hist + 1, 4);
    hist[4] = to;
    if (connected) {
        if (from == 0xE && to == 0xC) {
            before_strobe = st;
            strobe_out(d);
        } else if (from == 0x6 && to == 0xC) {
            byte_taken();
        } else if (to == 0x8) {
            c8_since = fake_now();
            if (d == 0x80) {
                selects++;
                if (st.phase == ZIP_FREE && st.latch == (1u << fake_zip.id)) {
                    if (fake_zip.deaf_selects > 0) fake_zip.deaf_selects--;
                    else enter(ZIP_COMMAND);
                }
            }
        } else if (from == 0x8 && d == 0x40) {
            if (fake_now() - c8_since < 30) error("reset pulse shorter than 30 us");
            resets++;
            enter(ZIP_FREE);
            st.orphan = false;
        }
    }
    static const uint8_t CONN[4] = {0x4, 0x6, 0x4, 0xC}, DISC[5] = {0xC, 0xE, 0xC, 0x4, 0xC};
    if (memcmp(hist, DISC, 5) == 0) {
        if (connected) st = before_strobe; /* that strobe was part of a disconnect, not a byte */
        pulse_done(d, true);
    } else if (memcmp(hist + 1, CONN, 4) == 0) {
        pulse_done(d, false);
    }
}

static uint8_t ppa_status(uint8_t c) {
    if (!connected) return 0x78; /* pull-ups */
    uint8_t r = (c & 2) ? 0x08 : 0; /* /ERROR answers /AUTOFD */
    if (st.phase == ZIP_FREE) return r;
    if (st.orphan) return (uint8_t)(r | 0x40);
    if (!ready()) {
        if (stopped() && fake_zip.wrong_phase)
            return (uint8_t)(r | (st.phase == ZIP_COMMAND ? 0xD0 : 0xC0));
        return (uint8_t)(r | 0x40);
    }
    if (st.phase != ZIP_COMMAND && c == 0x4) return (uint8_t)(byte_to_send() & 0xF0);
    if (st.phase != ZIP_COMMAND && c == 0x6) return (uint8_t)((byte_to_send() << 4) | 0x08);
    return (uint8_t)(r | phase_bits());
}

static uint8_t imm_status(void) {
    static const uint8_t KEY[6] = {0xAA, 0x55, 0x00, 0xFF, 0x87, 0x78};
    if (memcmp(data_hist + 2, KEY, 4) == 0) return 0xF8;
    if (memcmp(data_hist + 1, KEY, 5) == 0) return 0x58;
    if (memcmp(data_hist, KEY, 6) == 0) return imm_selected ? 0x78 : 0x70;
    return 0x78;
}

void fake_zip_on_op(const fake_call_t *call) {
    /* On the RP2350 a wait of n us only guarantees n-1. */
    if (call->op == FAKE_DELAY && call->value > 0) settled += call->value - 1;
    if (!fake_u23_enabled()) return;
    uint8_t c = ctrl_now(), d = data_now();
    if (board_drives_data() && (c & 9) == 1) error("control value that makes the drive drive the data lines");
    if (c != hist[4] || d != data_hist[5]) {
        if (connected && settled < 1) error("signals changed again within 1 us");
        settled = 0;
    }
    if (d != data_hist[5]) {
        memmove(data_hist, data_hist + 1, 5);
        data_hist[5] = d;
    }
    uint8_t from = hist[4];
    if (c != from) {
        if (kind == ZIP_PPA) {
            ctrl_changed(from, c, d);
        } else {
            memmove(hist, hist + 1, 4);
            hist[4] = c;
            if (c == 0xD) { /* the packet's command strobe */
                if (d == 0xE0) imm_selected = true;
                if ((d & 0xF0) == 0x30) imm_selected = false;
            }
        }
    }
    show(kind == ZIP_PPA ? ppa_status(c) : imm_status());
}

void fake_zip_attach(fake_zip_kind_t k) {
    static const char ID[] = "IOMEGA  ZIP 100         D.09";
    memset(&fake_zip, 0, sizeof fake_zip);
    fake_zip.id = 6;
    fake_zip.busy_us = 3;
    fake_zip.reply_len = 36;
    fake_zip.reply[1] = 0x80; /* removable */
    fake_zip.reply[4] = 31;
    memcpy(fake_zip.reply + 8, ID, 28);
    kind = k;
    memset(&st, 0, sizeof st);
    connected = imm_selected = false;
    settled = 0;
    memset(hist, 0x4, sizeof hist);
    memset(seq, 0xFF, sizeof seq);
    memset(seq_disc, 0, sizeof seq_disc);
    memset(data_hist, 0, sizeof data_hist);
    memset(done_cdb, 0, sizeof done_cdb);
    resets = selects = 0;
    last_error = "";
    fake_on_op = fake_zip_on_op;
}

int fake_zip_errors(void) { return st.errors; }
const char *fake_zip_last_error(void) { return last_error; }
bool fake_zip_connected(void) { return kind == ZIP_PPA ? connected : imm_selected; }
bool fake_zip_selected(void) { return st.phase != ZIP_FREE; }
int fake_zip_resets(void) { return resets; }
int fake_zip_selects(void) { return selects; }
const uint8_t *fake_zip_cdb(void) { return done_cdb; }
