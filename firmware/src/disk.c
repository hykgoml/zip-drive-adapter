#include "disk.h"

#define FAST_MS 1000u  /* INQUIRY-like commands answer at once */
#define DISK_MS 10000u /* the disk may have to spin up first */

#define SCSI_STATUS_MASK      0x3Eu
#define SCSI_CHECK_CONDITION  0x02u

#define SENSE_LEN 18u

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

static disk_result_t command(uint8_t id, const uint8_t *cdb, size_t cdb_len, uint8_t *in, size_t want) {
    disk_result_t r = {.err = DISK_OK, .want = want};
    r.link = ppa_command(id, cdb, cdb_len, DISK_MS, in, want, &r.got, &r.scsi_status);
    if (r.link != PPA_OK) {
        r.err = DISK_LINK;
    } else if (r.scsi_status & SCSI_STATUS_MASK) {
        r.err = DISK_STATUS;
        if ((r.scsi_status & SCSI_STATUS_MASK) == SCSI_CHECK_CONDITION) fetch_sense(id, &r);
    } else if (r.got < want) {
        r.err = DISK_SHORT;
    }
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
    const uint8_t cdb[10] = {0x28, 0, (uint8_t)(block >> 24), (uint8_t)(block >> 16),
                             (uint8_t)(block >> 8), (uint8_t)block, 0, 0, 1, 0};
    return command(id, cdb, sizeof cdb, buf, DISK_BLOCK);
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
