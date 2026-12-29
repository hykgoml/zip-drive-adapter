#include "mode_page.h"

const uint8_t *mode_page_next(const uint8_t *d, size_t n, size_t *pos) {
    if (n < 4) return NULL;
    size_t end = (size_t)d[0] + 1u; /* the reply's own length */
    if (end > n) end = n;
    if (*pos == 0) *pos = 4u + d[3]; /* header and block descriptors */
    if (*pos + 2u > end || (d[*pos] & 0x40u)) return NULL; /* subpages: not expected */
    const uint8_t *page = d + *pos;
    if (*pos + 2u + page[1] > end) return NULL;
    *pos += 2u + page[1];
    return page;
}

const uint8_t *mode_page_find(const uint8_t *d, size_t n, uint8_t code, size_t min_len) {
    size_t pos = 0;
    const uint8_t *p;
    while ((p = mode_page_next(d, n, &pos)) != NULL)
        if ((p[0] & 0x3Fu) == code) return p[1] >= min_len ? p : NULL;
    return NULL;
}
