#ifndef FAKE_ZIP_H
#define FAKE_ZIP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fake_board.h"

/* A simulated Zip on the fake board's DB25. It sees pin levels only, decodes
 * them itself, and answers with fake_stuck on the status pins.
 *
 * It takes the fake_on_op hook. A test that needs the hook too must call
 * fake_zip_on_op from its own. */

typedef enum { ZIP_PPA, ZIP_IMM } fake_zip_kind_t;
typedef enum { ZIP_FREE, ZIP_COMMAND, ZIP_DATA, ZIP_STATUS, ZIP_MESSAGE, ZIP_DATA_OUT } fake_zip_phase_t;

/* The answer to one extra query, matched on its whole CDB. */
typedef struct {
    uint8_t cdb[10];
    uint8_t sense[3];          /* fail with this instead of replying */
    bool data_and_sense;       /* send the reply, then fail with sense */
    bool then_no_disk;         /* the disk is gone after this */
    bool early_good;           /* early, but with status GOOD */
    int early;                 /* fail after this many CDB bytes, without taking the rest */
    size_t reply_len;
    uint8_t reply[255];
    int hits;                  /* times it was asked */
} fake_query_t;

typedef struct {
    int id;                    /* SCSI ID (default 6) */
    int deaf_selects;          /* ignore this many selections of our ID first */
    int deaf_after;            /* ignore selections after this many (0 = never) */
    unsigned busy_us;          /* time to get ready for each byte (default 3) */
    bool stop;                 /* stop answering at stop_phase, after stop_after bytes */
    bool wrong_phase;          /* with stop: show a wrong phase there instead of going quiet */
    uint8_t wrong_bits;        /* the wrong phase to show (default: one that fits nothing) */
    fake_zip_phase_t stop_phase;
    int stop_after;
    int stop_from;             /* stop only from this selection on (0 = always) */
    int garbled_modes;         /* this many MODE SENSEs after the second reset come back cut short */
    uint8_t reply[64];         /* INQUIRY data */
    size_t reply_len;
    uint8_t scsi_status;
    bool no_message;           /* go bus free right after the status byte */
    int stop_op;               /* stop applies to this command only (-1 = any) */

    /* The disk. */
    bool no_disk;
    bool jammed;               /* accepts an eject but keeps the disk */
    uint32_t blocks;           /* default 196608 */
    uint32_t block_size;       /* reported by READ CAPACITY (default 512) */
    uint64_t spun_up_at;       /* until then: 2/04/01 */
    int busy_answers;          /* answer this many TEST UNIT READYs with BUSY */
    uint8_t read_sense[3];     /* key/asc/ascq: every READ fails with this */
    uint8_t ready_sense[3];    /* the same for TEST UNIT READY */
    int sense_len;             /* bytes REQUEST SENSE returns (default 18) */
    uint8_t sense_status;      /* its SCSI status */
    unsigned read_delay_us;    /* before the first data byte of a READ */
    uint32_t bad_from, bad_count; /* READs reaching these blocks fail */
    uint8_t bad_sense[3];      /* with this (default 3/11/00) */
    bool bad_no_data;          /* they send nothing, even when asked to return bad data */
    int bad_retries;           /* but succeed with at least this many retries set (0 = never) */
    int corrupt_read;          /* flip a bit in byte 300 of the nth READ (1 = first) */
    bool mode_refused;         /* MODE SELECT fails with 5/26 */
    bool mode_ignored;         /* MODE SELECT says GOOD but changes nothing */
    bool reset_keeps_mode;     /* a reset does not restore the settings */
    bool mode_short;           /* MODE SENSE leaves out the end of the page */
    fake_query_t *queries;     /* allowed besides the built-in commands (default none) */
    int n_queries;
    size_t read_len;           /* bytes a READ returns (default 512) */
} fake_zip_cfg_t;

extern fake_zip_cfg_t fake_zip; /* change after fake_zip_attach */

void fake_zip_attach(fake_zip_kind_t kind); /* after fake_reset; sets defaults and the hook */
void fake_zip_on_op(const fake_call_t *call);

/* What the board did. */
int fake_zip_errors(void);            /* protocol violations; must stay 0 */
const char *fake_zip_last_error(void);
bool fake_zip_connected(void);
bool fake_zip_selected(void);         /* a command is unfinished: the SCSI bus is held */
int fake_zip_resets(void);
int fake_zip_selects(void);           /* selections of any ID */
const uint8_t *fake_zip_cdb(void);    /* last complete command */
const uint8_t *fake_zip_mode(void);   /* mode page 01, 8 bytes, as set now */
int fake_zip_mode_selects(void);      /* accepted for checking */
int fake_zip_ejects(void);            /* eject commands so far */
int fake_zip_reads(void);             /* READ commands so far */
uint8_t fake_zip_disk_byte(uint32_t block, int i); /* the disk's contents */

#endif
