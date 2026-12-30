/* The real firmware code with the simulated drive, talking on stdin/stdout (a
 * pseudo-terminal). For tests of the Mac program. Faults come from SIM_*
 * environment variables. Ends when the terminal closes, and then reports on stderr. */
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bus.h"
#include "console.h"
#include "fake_board.h"
#include "fake_zip.h"
#include "io.h"
#include "leds.h"

static bool open_port = true;
static long corrupt_frame, short_frame, frames, spare_drop_after, die_after, fault_after, no_restore_after, swap_after, break_after, hang_block;
static fake_query_t status;

static long env(const char *name, long otherwise) {
    const char *v = getenv(name);
    return v ? strtol(v, NULL, 0) : otherwise;
}

/* io.h, instead of fake_io.c */
bool io_connected(void) { return open_port; }

int io_getc(void) {
    static int empty;
    struct pollfd p = {.fd = 0, .events = POLLIN};
    if (!open_port) return -1;
    if (poll(&p, 1, empty > 200 ? 1 : 0) <= 0) {
        empty++;
        return -1;
    }
    unsigned char c;
    if (read(0, &c, 1) != 1) {
        open_port = false;
        return -1;
    }
    empty = 0;
    return c;
}

static void send_all(const uint8_t *d, size_t n) {
    while (n > 0 && open_port) {
        ssize_t w = write(1, d, n);
        if (w < 0 && errno != EINTR) open_port = false;
        if (w > 0) {
            d += w;
            n -= (size_t)w;
        }
    }
}

void io_write(const char *s) { /* \r\n, like the Pico SDK */
    for (; *s; s++) {
        if (*s == '\n') send_all((const uint8_t *)"\r", 1);
        send_all((const uint8_t *)s, 1);
    }
}

void io_write_raw(const void *data, size_t n) {
    static uint8_t copy[64 * 512];
    memcpy(copy, data, n);
    if (++frames == corrupt_frame) copy[n / 2] ^= 1;
    send_all(copy, frames == short_frame ? n / 2 : n); /* the SDK drops data after 500 ms */
}

static void on_op(const fake_call_t *c) {
    if (spare_drop_after && fake_zip_reads() >= spare_drop_after) status.reply[0x0E] = 120;
    if (fault_after && fake_zip_reads() >= fault_after && !fake_zip_selected() && !bus_faulted()) bus_fault("simulated");
    if (no_restore_after && fake_zip_reads() >= no_restore_after) fake_zip.reset_keeps_mode = fake_zip.mode_refused = true;
    if (swap_after && fake_zip_reads() == swap_after) { /* another disk: the next READ says so */
        status.reply[0x16] = 'Z';
        memcpy(fake_zip.read_sense, "\x06\x28\x00", 3);
    } else if (swap_after && fake_zip_reads() > swap_after) {
        memset(fake_zip.read_sense, 0, 3);
        swap_after = 0;
    }
    if (break_after && fake_zip_reads() >= break_after) memcpy(fake_zip.read_sense, "\x04\xE1\x00", 3);
    if (hang_block) {
        const uint8_t *d = fake_zip_cdb();
        long lba = (long)d[3] << 16 | (long)d[4] << 8 | d[5];
        fake_zip.stop = d[0] == 0x28 && lba <= hang_block && hang_block < lba + d[8];
        fake_zip.stop_op = 0x28;
        fake_zip.stop_phase = ZIP_DATA;
        fake_zip.wrong_phase = true;
    }
    if (die_after && fake_zip_reads() >= die_after) {
        fake_zip.stop = true; /* the drive stops answering, once */
        fake_zip.stop_op = 0x28;
        fake_zip.stop_phase = ZIP_DATA;
        fake_zip.wrong_phase = true;
        die_after = 0;
    } else if (!hang_block && fake_zip.stop && !fake_zip_selected()) {
        fake_zip.stop = env("SIM_DEAD", 0) != 0;
    }
    fake_zip_on_op(c);
}

int main(void) {
    fake_reset(1);
    leds_init();
    bus_init();
    console_init();
    fake_zip_attach(ZIP_PPA);
    fake_zip.busy_us = 0;
    fake_zip.blocks = (uint32_t)env("SIM_BLOCKS", 2048);
    fake_zip.bad_from = (uint32_t)env("SIM_BAD", 0);
    fake_zip.bad_count = (uint32_t)env("SIM_BAD_COUNT", 0);
    if (env("SIM_BAD_KEY", 3) == 4) memcpy(fake_zip.bad_sense, "\x04\xE1\x00", 3);
    fake_zip.bad_no_data = env("SIM_BAD_NO_DATA", 0) != 0;
    fake_zip.bad_retries = (int)env("SIM_BAD_RETRIES", 0);
    fake_zip.corrupt_read = (int)env("SIM_FLIP", 0);
    break_after = env("SIM_BREAK", 0);
    hang_block = env("SIM_HANG", 0);
    long key = env("SIM_SENSE", 0);
    if (key) {
        fake_zip.read_sense[0] = (uint8_t)key;
        fake_zip.read_sense[1] = 0x44;
    }
    corrupt_frame = env("SIM_CORRUPT", 0);
    short_frame = env("SIM_SHORT", 0);
    fault_after = env("SIM_FAULT", 0);
    no_restore_after = env("SIM_NO_RESTORE", 0);
    swap_after = env("SIM_SWAP", 0);
    spare_drop_after = env("SIM_SPARE_DROP", 0);
    die_after = env("SIM_DIE", 0);

    static const uint8_t PAGE[22] = {0x02, 0x3D, 0, 2, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 126, 0, 0, 0, 126, 0, 0, 0};
    memcpy(status.cdb, "\x06\0\x02\0\x3F\0", 6);
    memcpy(status.reply, PAGE, sizeof PAGE);
    status.reply[0x0E] = (uint8_t)env("SIM_SPARES", 126);
    uint32_t last = fake_zip.blocks - 1u;
    for (int i = 0; i < 4; i++) status.reply[5 + i] = (uint8_t)(last >> (24 - 8 * i));
    const char *serial = getenv("SIM_SERIAL");
    snprintf((char *)status.reply + 0x16, 19, "%-18s", serial ? serial : "SIMULATED000000001");
    status.reply_len = 63;
    fake_zip.queries = &status;
    fake_zip.n_queries = 1;
    fake_on_op = on_op;

    console_banner();
    while (open_port) {
        int c = io_getc();
        if (c >= 0) console_feed(c);
        console_service();
        if (c < 0) usleep(500);
    }
    fprintf(stderr, "SIM mode=%02X%02X errors=%d reads=%d selected=%d\n", fake_zip_mode()[2], fake_zip_mode()[3],
            fake_zip_errors(), fake_zip_reads(), fake_zip_selected());
    return 0;
}
