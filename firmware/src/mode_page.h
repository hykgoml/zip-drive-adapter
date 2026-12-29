#ifndef MODE_PAGE_H
#define MODE_PAGE_H

#include <stddef.h>
#include <stdint.h>

/* Looking at a MODE SENSE(6) reply of n bytes. Lengths in it are not trusted.
 * A page is: code (low 6 bits), length of the rest, then the rest. */

/* Steps through the pages. Start with *pos = 0. Returns the next page that is
 * completely there, or NULL. */
const uint8_t *mode_page_next(const uint8_t *d, size_t n, size_t *pos);

/* The page with this code and at least min_len bytes after its length, or NULL. */
const uint8_t *mode_page_find(const uint8_t *d, size_t n, uint8_t code, size_t min_len);

#endif
