#ifndef RESCUE_H
#define RESCUE_H

#include <stdbool.h>

/* 'rescue check': tries the gentle read settings (no replacing of weak blocks,
 * few retries), then makes sure the original ones are back. Nothing is saved in
 * the drive. Returns and ends like zip_run. */
const char *rescue_check_run(bool force);

/* 'rescue serve': the board side of tools/zipimage.py. The protocol is in
 * docs/superpowers/specs/2026-12-28-rescue-design.md, step 2. */
const char *rescue_serve_run(bool force);

#endif
