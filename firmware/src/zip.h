#ifndef ZIP_H
#define ZIP_H

#include <stdbool.h>
#include <stdint.h>

/* The 'zip' command: finds the drive, reads its ID with INQUIRY and prints it.
 * Never touches a disk. Returns NULL or an error message; ends in bus_safe().
 * force skips the jumper check. */
const char *zip_run(bool force);

/* 'disk': is a disk in, and how big is it? 'read': print one block. Both are
 * read-only and otherwise behave like zip_run. */
const char *zip_disk_run(bool force);
const char *zip_read_run(uint32_t block, bool force);

/* 'eject': ejects the disk and checks that it is gone. */
const char *zip_eject_run(bool force);

#endif
