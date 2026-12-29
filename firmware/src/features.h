#ifndef FEATURES_H
#define FEATURES_H

#include <stdbool.h>

/* The 'features' command: sends a fixed list of queries that may help with
 * data recovery and prints the answers. Changes no setting. Needs a disk.
 * Returns and ends like zip_run. */
const char *features_run(bool force);

#endif
