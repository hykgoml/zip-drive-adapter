#include "disk.h"

#include <string.h>

#include "mode_page.h"

#define FAST_MS 1000u  /* INQUIRY-like commands answer at once */
#define DISK_MS 10000u /* the disk may have to spin up first */

#define SCSI_STATUS_MASK      0x3Eu
#define SCSI_CHECK_CONDITION  0x02u

#define SENSE_LEN 18u

static uint32_t patience_ms = DISK_MS;
void disk_set_patience(uint32_t ms) { patience_ms = ms ? ms : DISK_MS; }

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* Asks the drive what went wrong. */
static void fetch_sense(uint8_t id, disk_result_t *r) {
    static const uint8_t CDB[6] = {0x03, 0, 0, 0, SENSE_LEN, 0};
    uint8_t s[SENSE_LEN] = {0}, status;
    size_t got;
    r->link = ppa_command(id, CDB, sizeof CDB, FAST_MS, s, sizeof s, &got, &status);
    if (r->link != PPA_OK) {
        r->err = DISK_LINK;
    } else if ((status & SCSI_STATUS_MASK) == 0 && got >= 3) { /* else DISK_STATUS stands */
        r->err = DISK_SENSE;
        r->key = s[2] & 0x0Fu;
        r->asc = s[12];
        r->ascq = s[13];
    }
}

/* Turns r->link and r->scsi_status into the result. */
static void judge(uint8_t id, disk_result_t *r) {
    if (r->link != PPA_OK) {
        r->err = DISK_LINK;
    } else if (r->scsi_status & SCSI_STATUS_MASK) {
        r->err = DISK_STATUS;
        if ((r->scsi_status & SCSI_STATUS_MASK) == SCSI_CHECK_CONDITION) fetch_sense(id, r);
    } else if (r->got < r->want) {
        r->err = DISK_SHORT;
    }
}

static disk_result_t command(uint8_t id, const uint8_t *cdb, size_t cdb_len, uint8_t *in, size_t want) {
    disk_result_t r = {.err = DISK_OK, .want = want};
    r.link = ppa_command(id, cdb, cdb_len, patience_ms, in, want, &r.got, &r.scsi_status);
    judge(id, &r);
    return r;
}

disk_result_t disk_test_ready(uint8_t id) {
    static const uint8_t CDB[6] = {0};
    return command(id, CDB, sizeof CDB, NULL, 0);
}

disk_result_t disk_capacity(uint8_t id, uint32_t *blocks, uint32_t *block_size) {
    static const uint8_t CDB[10] = {0x25};
    uint8_t d[8] = {0};
    disk_result_t r = command(id, CDB, sizeof CDB, d, sizeof d);
    if (r.err == DISK_OK) {
        *blocks = get32(d) + 1u; /* the drive reports the last block number */
        *block_size = get32(d + 4);
    }
    return r;
}

disk_result_t disk_read_block(uint8_t id, uint32_t block, uint8_t buf[DISK_BLOCK]) {
    return disk_read_blocks(id, block, 1, buf);
}

disk_result_t disk_read_blocks(uint8_t id, uint32_t block, uint32_t count, uint8_t *buf) {
    if (count == 0 || count > DISK_CHUNK) return (disk_result_t){.err = DISK_LINK, .link = PPA_REFUSED};
    const uint8_t cdb[10] = {0x28, 0, (uint8_t)(block >> 24), (uint8_t)(block >> 16),
                             (uint8_t)(block >> 8), (uint8_t)block, 0, 0, (uint8_t)count, 0};
    return command(id, cdb, sizeof cdb, buf, count * DISK_BLOCK);
}

disk_result_t disk_eject(uint8_t id) {
    static const uint8_t CDB[6] = {0x1B, 0, 0, 0, 0x02, 0}; /* START STOP UNIT: stop, eject */
    return command(id, CDB, sizeof CDB, NULL, 0);
}

disk_result_t disk_query(uint8_t id, const uint8_t *cdb, size_t cdb_len, uint8_t *buf, size_t cap) {
    disk_result_t r = command(id, cdb, cdb_len, buf, cap);
    if (r.err == DISK_SHORT) r.err = DISK_OK;
    return r;
}

/* A MODE SENSE reply and MODE SELECT data: header 4, block descriptor 8, page 01. */
#define MODE_LEN 20u

disk_result_t disk_get_recovery(uint8_t id, uint8_t settings[DISK_RECOVERY_LEN]) {
    static const uint8_t CDB[6] = {0x1A, 0, 0x01, 0, 0x40, 0};
    uint8_t d[0x40];
    disk_result_t r = disk_query(id, CDB, sizeof CDB, d, sizeof d);
    if (r.err != DISK_OK) return r;
    const uint8_t *page = mode_page_find(d, r.got, 0x01, DISK_RECOVERY_LEN);
    /* disk_set_recovery sends back exactly this layout */
    if (!page || page[1] != DISK_RECOVERY_LEN || page != d + 12 || d[3] != 8 || (get32(d + 8) & 0xFFFFFFu) != DISK_BLOCK)
        r.err = DISK_ODD;
    else memcpy(settings, page + 2, DISK_RECOVERY_LEN);
    return r;
}

disk_result_t disk_set_recovery(uint8_t id, const uint8_t settings[DISK_RECOVERY_LEN]) {
    static const uint8_t CDB[6] = {0x15, 0x10, 0, 0, MODE_LEN, 0}; /* bit 0 of byte 1 (save) stays 0 */
    uint8_t d[MODE_LEN] = {0, 0, 0, 8, 0, 0, 0, 0, 0, 0, DISK_BLOCK >> 8, 0, 0x01, DISK_RECOVERY_LEN};
    memcpy(d + 14, settings, DISK_RECOVERY_LEN);
    disk_result_t r = {.err = DISK_OK};
    r.link = ppa_command_out(id, CDB, sizeof CDB, patience_ms, d, sizeof d, &r.scsi_status);
    judge(id, &r);
    return r;
}
