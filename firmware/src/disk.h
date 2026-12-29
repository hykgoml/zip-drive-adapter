#ifndef DISK_H
#define DISK_H

#include <stddef.h>
#include <stdint.h>

#include "ppa.h"

/* SCSI disk commands over PPA. No printing, no waiting for the disk.
 * Each call sends one command and, if the drive reports a problem, fetches the
 * sense data. Never writes or formats; only disk_eject ejects. */

#define DISK_BLOCK 512u

typedef enum {
    DISK_OK,
    DISK_LINK,   /* .link says what went wrong; see also ppa_last_step */
    DISK_SENSE,  /* .key/.asc/.ascq are valid */
    DISK_STATUS, /* other SCSI status, in .scsi_status */
    DISK_SHORT,  /* only .got bytes of .want came */
} disk_err_t;

typedef struct {
    disk_err_t err;
    ppa_err_t link;
    uint8_t scsi_status;
    uint8_t key, asc, ascq;
    size_t got, want;
} disk_result_t;

disk_result_t disk_test_ready(uint8_t id);
disk_result_t disk_capacity(uint8_t id, uint32_t *blocks, uint32_t *block_size);
disk_result_t disk_read_block(uint8_t id, uint32_t block, uint8_t buf[DISK_BLOCK]);
disk_result_t disk_eject(uint8_t id);

/* Any other query. .got tells how much came; fewer than cap bytes is fine.
 * The caller answers for the command being harmless. */
disk_result_t disk_query(uint8_t id, const uint8_t *cdb, size_t cdb_len, uint8_t *buf, size_t cap);

#endif
