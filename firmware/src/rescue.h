#ifndef RESCUE_H
#define RESCUE_H

#include <stdbool.h>

/* 'rescue check': tries the gentle read settings (no replacing of weak blocks,
 * few retries), then makes sure the original ones are back. Nothing is saved in
 * the drive. Returns and ends like zip_run. */
const char *rescue_check_run(bool force);

#endif
