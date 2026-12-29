#ifndef ZIP_H
#define ZIP_H

#include <stdbool.h>

/* The 'zip' command: finds the drive, reads its ID with INQUIRY and prints it.
 * Never touches a disk. Returns NULL or an error message; ends in bus_safe().
 * force skips the jumper check. */
const char *zip_run(bool force);

#endif
