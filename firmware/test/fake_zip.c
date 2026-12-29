#include "fake_zip.h"

#include <string.h>

#include "board.h"

fake_zip_cfg_t fake_zip;

typedef struct {
    fake_zip_phase_t phase;
    bool orphan;       /* disconnected mid-command: ignores strobes until reset */
    int count;         /* bytes moved in this phase */
    uint64_t ready_at;
    uint8_t cdb[10];
    uint8_t mode[8];   /* page 01, current */
    uint8_t out[20];   /* data being received */
    int mode_selects;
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
static uint8_t done_cdb[10];
static uint8_t reply[64 * 512];    /* data of the current command */
static size_t reply_len;
static uint8_t scsi_status;
static uint8_t sense[3];      /* waiting for REQUEST SENSE */
static bool attention;        /* unit attention: just reset */
static int reads, ejects;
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
    if (selects < fake_zip.stop_from) return false;
    if (fake_zip.stop_op >= 0 && (st.phase == ZIP_COMMAND || done_cdb[0] != fake_zip.stop_op)) return false;
    return fake_zip.stop && st.phase == fake_zip.stop_phase && st.count >= fake_zip.stop_after;
}

static bool ready(void) { return fake_now() >= st.ready_at && !stopped(); }

static void enter(fake_zip_phase_t p) {
    st.phase = p;
    st.count = 0;
    st.ready_at = fake_now() + fake_zip.busy_us;
}

static uint8_t byte_to_send(void) {
    if (st.phase == ZIP_DATA) return reply[st.count];
    if (st.phase == ZIP_STATUS) return scsi_status;
    return 0; /* COMMAND COMPLETE */
}

static const uint8_t MODE_DEFAULT[8] = {0x01, 0x06, 0xC8, 0x16, 0, 0, 0, 0}; /* as on a real Z100P2 */

static uint8_t phase_bits(void) {
    switch (st.phase) {
    case ZIP_COMMAND: return 0xE0;
    case ZIP_DATA: return 0xD0;
    case ZIP_DATA_OUT: return 0xC0;
    case ZIP_STATUS:
    case ZIP_MESSAGE: return 0xF0;
    default: return 0;
    }
}

uint8_t fake_zip_disk_byte(uint32_t block, int i) {
    if (i == 510) return 0x55;
    if (i == 511) return 0xAA;
    return (uint8_t)(block * 7 + (block >> 8) * 13 + (block >> 16) * 31 + (uint32_t)i * 37 + ((uint32_t)i >> 8));
}

static void put32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (24 - 8 * i));
}

static void fail(uint8_t key, uint8_t asc, uint8_t ascq) {
    sense[0] = key;
    sense[1] = asc;
    sense[2] = ascq;
    scsi_status = 0x02;
}

/* Problems every disk command reports first. True = failed. */
static bool not_ready(void) {
    if (attention) {
        attention = false;
        fail(6, 0x29, 0);
    } else if (fake_zip.no_disk) {
        fail(2, 0x3A, 0);
    } else if (fake_now() < fake_zip.spun_up_at) {
        fail(2, 0x04, 0x01);
    } else {
        return false;
    }
    return true;
}

static int cdb_len(uint8_t op) { return (op >> 5) == 0 ? 6 : 10; }

/* The command is complete: prepare its data and status. */
static void execute(void) {
    const uint8_t *c = done_cdb;
    uint32_t lba = (uint32_t)c[2] << 24 | (uint32_t)c[3] << 16 | (uint32_t)c[4] << 8 | c[5];
    unsigned delay = 0;
    memset(reply, 0, sizeof reply);
    reply_len = 0;
    scsi_status = 0;
    switch (c[0]) {
    case 0x12: /* INQUIRY: works whatever the disk is doing */
        memcpy(reply, fake_zip.reply, sizeof fake_zip.reply);
        reply_len = fake_zip.reply_len;
        scsi_status = fake_zip.scsi_status;
        break;
    case 0x03: /* REQUEST SENSE */
        reply[0] = 0x70;
        reply[2] = sense[0] | 0xA0; /* other bits must be masked off */
        reply[7] = 10;
        reply[12] = sense[1];
        reply[13] = sense[2];
        reply_len = c[4] < fake_zip.sense_len ? c[4] : (size_t)fake_zip.sense_len;
        scsi_status = fake_zip.sense_status;
        memset(sense, 0, sizeof sense);
        break;
    case 0x00: /* TEST UNIT READY */
        if (fake_zip.busy_answers > 0) {
            fake_zip.busy_answers--;
            scsi_status = 0x08;
        } else if (!not_ready() && fake_zip.ready_sense[0]) {
            fail(fake_zip.ready_sense[0], fake_zip.ready_sense[1], fake_zip.ready_sense[2]);
        }
        break;
    case 0x25: /* READ CAPACITY */
        if (not_ready()) break;
        put32(reply, fake_zip.blocks - 1);
        put32(reply + 4, fake_zip.block_size);
        reply_len = 8;
        break;
    case 0x28: /* READ(10) */
        reads++;
        if (c[7] != 0 || c[8] < 1 || c[8] > 64) error("read of other than 1 to 64 blocks");
        if (not_ready()) break;
        if (fake_zip.read_sense[0]) {
            fail(fake_zip.read_sense[0], fake_zip.read_sense[1], fake_zip.read_sense[2]);
        } else if (lba + c[8] > fake_zip.blocks) {
            fail(5, 0x21, 0);
        } else {
            int n = c[8];
            bool damaged = false;
            if (fake_zip.bad_count && lba < fake_zip.bad_from + fake_zip.bad_count && lba + (uint32_t)n > fake_zip.bad_from &&
                !(fake_zip.bad_retries && st.mode[3] >= fake_zip.bad_retries)) {
                const uint8_t *s = fake_zip.bad_sense;
                damaged = n == 1 && (st.mode[2] & 0x20) && !fake_zip.bad_no_data; /* TB: the data comes anyway */
                if (!damaged) n = lba < fake_zip.bad_from ? (int)(fake_zip.bad_from - lba) : 0; /* the good ones come first */
                if (s[0]) fail(s[0], s[1], s[2]);
                else fail(3, 0x11, 0);
            }
            for (int b = 0; b < n; b++)
                for (int i = 0; i < 512; i++) reply[b * 512 + i] = fake_zip_disk_byte(lba + (uint32_t)b, i);
            if (damaged) memset(reply + 100, 0xEE, 8);
            if (reads == fake_zip.corrupt_read) reply[300] ^= 0x10;
            reply_len = n == 1 ? fake_zip.read_len : (size_t)n * 512;
            delay = fake_zip.read_delay_us;
        }
        break;
    case 0x1B: /* START STOP UNIT: only stop + eject is allowed */
        ejects++;
        if (memcmp(c, "\x1B\0\0\0\x02\0", 6) != 0) error("START STOP UNIT other than eject");
        if (!not_ready() && !fake_zip.jammed) fake_zip.no_disk = true;
        break;
    case 0x15: /* MODE SELECT(6): only the rescue form */
        if (memcmp(c, "\x15\x10\0\0\x14\0", 6) != 0) {
            error("MODE SELECT other than the rescue form");
            fail(5, 0x24, 0);
            break;
        }
        enter(ZIP_DATA_OUT);
        return;
    default: {
        fake_query_t *q = NULL;
        for (int i = 0; i < fake_zip.n_queries; i++)
            if (memcmp(fake_zip.queries[i].cdb, c, (size_t)cdb_len(c[0])) == 0) q = &fake_zip.queries[i];
        if (!q && memcmp(c, "\x1A\0\x01\0\x40\0", 6) == 0) {
            memcpy(reply, "\x13\0\0\x08\0\0\0\0\0\0\x02\0", 12);
            memcpy(reply + 12, st.mode, 8);
            reply[12] |= 0x80; /* PS: must not be sent back */
            reply_len = fake_zip.mode_short ? 15 : 20;
            if (resets > 1 && fake_zip.garbled_modes > 0) {
                fake_zip.garbled_modes--;
                reply_len = 15;
            }
            break;
        }
        if (!q) {
            error("command outside the allowed set");
            fail(5, 0x20, 0);
            break;
        }
        q->hits++;
        if (q->sense[0]) {
            fail(q->sense[0], q->sense[1], q->sense[2]);
        }
        if (!q->sense[0] || q->data_and_sense) {
            memcpy(reply, q->reply, sizeof q->reply);
            reply_len = q->reply_len;
        }
        if (q->then_no_disk) fake_zip.no_disk = true;
    }
    }
    enter(reply_len > 0 ? ZIP_DATA : ZIP_STATUS);
    st.ready_at += delay;
}

static void mode_select(void) {
    static const uint8_t HEAD[14] = {0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 2, 0, 0x01, 0x06}, MASK[6] = {0xEF, 0xFF};
    st.mode_selects++;
    if (memcmp(st.out, HEAD, 14) != 0) error("malformed MODE SELECT data");
    for (int i = 0; i < 6; i++)
        if ((st.out[14 + i] ^ st.mode[2 + i]) & ~MASK[i]) error("MODE SELECT changes a fixed setting");
    if (fake_zip.mode_refused) fail(5, 0x26, 0);
    else if (!fake_zip.mode_ignored) memcpy(st.mode + 2, st.out + 14, 6);
}

/* /AUTOFD pulse with /SELIN low: the board gives us a byte. */
static void strobe_out(uint8_t d) {
    if (st.orphan) return;
    if (st.phase == ZIP_FREE) {
        st.latch = d;
        return;
    }
    if (st.phase == ZIP_DATA_OUT && ready()) {
        st.out[st.count++] = d;
        st.ready_at = fake_now() + fake_zip.busy_us;
        if (st.count == (int)sizeof st.out) {
            mode_select();
            enter(ZIP_STATUS);
        }
        return;
    }
    if (st.phase != ZIP_COMMAND || !ready()) {
        error("byte sent while the drive was not asking for one");
        return;
    }
    st.cdb[st.count++] = d;
    st.ready_at = fake_now() + fake_zip.busy_us;
    for (int i = 0; i < fake_zip.n_queries; i++) {
        fake_query_t *q = &fake_zip.queries[i];
        if (q->early != st.count || memcmp(q->cdb, st.cdb, (size_t)st.count) != 0) continue;
        q->hits++;
        memcpy(done_cdb, st.cdb, sizeof done_cdb);
        reply_len = 0;
        if (q->early_good) scsi_status = 0;
        else fail(5, 0x24, 0);
        enter(ZIP_STATUS);
        return;
    }
    if (st.count == cdb_len(st.cdb[0])) {
        memcpy(done_cdb, st.cdb, sizeof done_cdb);
        execute();
    }
}

/* Second nibble taken: one byte done. */
static void byte_taken(void) {
    if (st.orphan) return;
    if (st.phase == ZIP_FREE || st.phase == ZIP_COMMAND || st.phase == ZIP_DATA_OUT || !ready()) {
        error("byte read while the drive had none ready");
        return;
    }
    st.count++;
    st.ready_at = fake_now() + fake_zip.busy_us;
    if (st.phase == ZIP_DATA) {
        if ((size_t)st.count == reply_len) enter(ZIP_STATUS);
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
                if (st.phase == ZIP_FREE && st.latch == (1u << fake_zip.id) &&
                    !(fake_zip.deaf_after && selects > fake_zip.deaf_after)) {
                    if (fake_zip.deaf_selects > 0) fake_zip.deaf_selects--;
                    else enter(ZIP_COMMAND);
                }
            }
        } else if (from == 0x8 && d == 0x40) {
            if (fake_now() - c8_since < 30) error("reset pulse shorter than 30 us");
            resets++;
            enter(ZIP_FREE);
            st.orphan = false;
            attention = true;
            if (!fake_zip.reset_keeps_mode) memcpy(st.mode, MODE_DEFAULT, 8);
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
        if (stopped() && fake_zip.wrong_phase && fake_zip.wrong_bits) return (uint8_t)(r | fake_zip.wrong_bits);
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
    fake_zip.stop_op = -1;
    fake_zip.sense_len = 18;
    fake_zip.blocks = 196608;
    fake_zip.block_size = 512;
    fake_zip.read_len = 512;
    memset(sense, 0, sizeof sense);
    attention = false;
    reads = ejects = 0;
    fake_zip.reply[1] = 0x80; /* removable */
    fake_zip.reply[4] = 31;
    memcpy(fake_zip.reply + 8, ID, 28);
    kind = k;
    memset(&st, 0, sizeof st);
    memcpy(st.mode, MODE_DEFAULT, 8);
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
const uint8_t *fake_zip_mode(void) { return st.mode; }
int fake_zip_mode_selects(void) { return st.mode_selects; }
int fake_zip_ejects(void) { return ejects; }
int fake_zip_reads(void) { return reads; }
int fake_zip_selects(void) { return selects; }
const uint8_t *fake_zip_cdb(void) { return done_cdb; }
