#ifndef ZIP_SESSION_H
#define ZIP_SESSION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "disk.h"

/* What the drive commands (zip.c, features.c) share. */

/* A command's part of the work, once the drive is found. Returns NULL (done, or
 * the bus faulted) or an error message. */
typedef const char *(*zip_work_fn)(uint8_t id, const uint8_t *inquiry);

/* Everything around the work: jumper check, bus setup, finding the drive, safe
 * ending. verbose prints that the interface was found. */
const char *zip_session(bool force, zip_work_fn work, bool verbose);

/* Waits until the disk is ready, then reads its size. False = *err is set. */
bool zip_open_disk(uint8_t id, uint32_t *blocks, uint32_t *block_size, const char **err);

/* Message for a failed disk command (NULL after a bus fault). */
const char *zip_disk_error(const disk_result_t *r);

/* Offset, hex and text, 16 bytes a line. */
void zip_dump(const char *indent, const uint8_t *d, size_t n);

#endif
