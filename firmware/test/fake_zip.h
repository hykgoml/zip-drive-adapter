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
typedef enum { ZIP_FREE, ZIP_COMMAND, ZIP_DATA, ZIP_STATUS, ZIP_MESSAGE } fake_zip_phase_t;

typedef struct {
    int id;                    /* SCSI ID (default 6) */
    int deaf_selects;          /* ignore this many selections of our ID first */
    unsigned busy_us;          /* time to get ready for each byte (default 3) */
    bool stop;                 /* stop answering at stop_phase, after stop_after bytes */
    bool wrong_phase;          /* with stop: show a wrong phase there instead of going quiet */
    fake_zip_phase_t stop_phase;
    int stop_after;
    uint8_t reply[64];         /* INQUIRY data */
    size_t reply_len;
    uint8_t scsi_status;
    bool no_message;           /* go bus free right after the status byte */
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
const uint8_t *fake_zip_cdb(void);    /* last complete 6-byte command */

#endif
