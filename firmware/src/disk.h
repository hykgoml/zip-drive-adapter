#ifndef DISK_H
#define DISK_H

#include <stddef.h>
#include <stdint.h>

#include "ppa.h"

/* SCSI disk commands over PPA. No printing, no waiting for the disk.
 * Each call sends one command and, if the drive reports a problem, fetches the
 * sense data. Never writes or formats; only disk_eject ejects and
 * only disk_set_recovery changes a setting. */

#define DISK_BLOCK 512u

typedef enum {
    DISK_OK,
    DISK_LINK,   /* .link says what went wrong; see also ppa_last_step */
    DISK_SENSE,  /* .key/.asc/.ascq are valid */
    DISK_STATUS, /* other SCSI status, in .scsi_status */
    DISK_SHORT,  /* only .got bytes of .want came */
    DISK_ODD,    /* the reply doesn't make sense */
} disk_err_t;

typedef struct {
    disk_err_t err;
    ppa_err_t link;
    uint8_t scsi_status;
    uint8_t key, asc, ascq;
    size_t got, want;
} disk_result_t;

/* How long the drive may take per step of a command; 0 = the default, 10 s. */
void disk_set_patience(uint32_t ms);

disk_result_t disk_test_ready(uint8_t id);
disk_result_t disk_capacity(uint8_t id, uint32_t *blocks, uint32_t *block_size);
disk_result_t disk_read_block(uint8_t id, uint32_t block, uint8_t buf[DISK_BLOCK]);
#define DISK_CHUNK 64u /* most blocks per read */
disk_result_t disk_read_blocks(uint8_t id, uint32_t block, uint32_t count, uint8_t *buf);
disk_result_t disk_eject(uint8_t id);

/* The error recovery settings: mode page 01 without its two header bytes. Byte 0
 * holds flags, byte 1 the read retries. Setting them is never permanent. */
#define DISK_RECOVERY_LEN 6u
#define DISK_ARRE 0x40u /* in byte 0: replace weak blocks when reading */
#define DISK_TB 0x20u   /* in byte 0: return bad data too, with its error */
disk_result_t disk_get_recovery(uint8_t id, uint8_t settings[DISK_RECOVERY_LEN]);
disk_result_t disk_set_recovery(uint8_t id, const uint8_t settings[DISK_RECOVERY_LEN]);

/* Any other query. .got tells how much came; fewer than cap bytes is fine.
 * The caller answers for the command being harmless. */
disk_result_t disk_query(uint8_t id, const uint8_t *cdb, size_t cdb_len, uint8_t *buf, size_t cap);

#endif
