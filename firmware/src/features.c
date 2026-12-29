#include "features.h"

#include <stddef.h>
#include <stdint.h>

#include "console.h"
#include "disk.h"
#include "leds.h"
#include "zip_session.h"

/* Layouts of the Iomega pages: philpem.me.uk "Iomega Zip and Jaz drive notes".
 * They come from other Zip models, so replies are checked before use. */

#define SPARES_FULL 126u /* per side; grc.com */

static uint32_t disk_blocks, disk_block_size;

static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t get32(const uint8_t *p) { return get16(p) << 16 | get16(p + 2); }

static const char *on_off(bool on) { return on ? "on" : "off"; }
static const char *can_change(bool yes) { return yes ? "can be changed" : "fixed"; }

/* ---- interpreting replies: print nothing if a reply doesn't look right ---- */

static void show_disk_status(const uint8_t *d, size_t n) {
    if (n < 20) return;
    /* The newer form starts with two more bytes: page number and length. */
    if (n >= 22 && get32(d + 5) == disk_blocks - 1u && get32(d + 9) == disk_block_size) d += 2;
    else if (get32(d + 3) != disk_blocks - 1u || get32(d + 7) != disk_block_size) return;
    out_printf("  spare sectors left: side 0 %u of %u, side 1 %u of %u\n", (unsigned)get16(d + 11), SPARES_FULL,
               (unsigned)get16(d + 15), SPARES_FULL);
    out_printf("  bad sectors replaced: side 0 %u, side 1 %u\n", (unsigned)get16(d + 13), (unsigned)get16(d + 17));
    unsigned protection = d[19] & 0x0Fu;
    if (protection) out_printf("  protection: code %X\n", protection);
    else out_printf("  protection: none\n");
}

/* Steps through the pages of a MODE SENSE(6) reply. Start with *pos = 0. Returns
 * the next page that is completely there, or NULL. */
static const uint8_t *next_page(const uint8_t *d, size_t n, size_t *pos) {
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

static const uint8_t *find_page(const uint8_t *d, size_t n, uint8_t code, size_t min_len) {
    size_t pos = 0;
    const uint8_t *p;
    while ((p = next_page(d, n, &pos)) != NULL)
        if ((p[0] & 0x3Fu) == code) return p[1] >= min_len ? p : NULL;
    return NULL;
}

static void show_error_page(const uint8_t *d, size_t n) {
    const uint8_t *p = find_page(d, n, 0x01, 2);
    if (!p) return;
    out_printf("  replace weak blocks when reading (ARRE): %s\n", on_off(p[2] & 0x40u));
    out_printf("  return bad data anyway (TB): %s\n", on_off(p[2] & 0x20u));
    out_printf("  read retries: %u\n", p[3]);
}

static void show_error_page_changeable(const uint8_t *d, size_t n) {
    const uint8_t *p = find_page(d, n, 0x01, 2);
    if (!p) return;
    out_printf("  replace weak blocks when reading (ARRE): %s\n", can_change(p[2] & 0x40u));
    out_printf("  return bad data anyway (TB): %s\n", can_change(p[2] & 0x20u));
    out_printf("  read retries: %s\n", can_change(p[3]));
}

static void show_iomega_page(const uint8_t *d, size_t n) {
    const uint8_t *p = find_page(d, n, 0x2F, 4);
    if (!p) return;
    out_printf("  flags: %02X\n", p[2]);
    out_printf("  maximum read retries: %u\n", p[5] & 0x0Fu);
    if (p[3]) out_printf("  spin down after: %u min\n", p[3]);
    else out_printf("  spin down after: never\n");
    if (p[4]) out_printf("  park timer: %u\n", p[4]); /* unit not documented */
    else out_printf("  park timer: never\n");
}

static void show_iomega_page_changeable(const uint8_t *d, size_t n) {
    const uint8_t *p = find_page(d, n, 0x2F, 4);
    if (!p) return;
    out_printf("  flags that can be changed: %02X\n", p[2]);
    out_printf("  maximum read retries: %s\n", can_change(p[5] & 0x0Fu));
    out_printf("  spin down after: %s\n", can_change(p[3]));
    out_printf("  park timer: %s\n", can_change(p[4]));
}

static void show_page_list(const uint8_t *d, size_t n) {
    size_t pos = 0;
    const uint8_t *p = next_page(d, n, &pos);
    if (!p) return;
    out_printf("  pages:");
    for (; p; p = next_page(d, n, &pos)) out_printf(" %02X", p[0] & 0x3Fu);
    out_printf("\n");
}

static void show_defect_length(const uint8_t *d, size_t n) {
    if (n >= 4) out_printf("  defect list: %u bytes\n", (unsigned)get16(d + 2));
}

static void show_memory_size(const uint8_t *d, size_t n) {
    if (n >= 4) out_printf("  memory: %lu bytes\n", (unsigned long)(get32(d) & 0xFFFFFFu));
}

/* ---- the queries ---- */

typedef struct {
    const char *name;
    uint8_t cdb_len, cap; /* cap = the allocation length in the CDB */
    bool pages;           /* "invalid field" means that this page doesn't exist */
    uint8_t cdb[10];
    void (*show)(const uint8_t *d, size_t n);
} query_t;

/* The complete list. Nothing here writes to the disk, changes a setting or
 * sends data to the drive; keep it that way. */
static const query_t QUERIES[] = {
    {"Iomega disk status", 6, 0x3F, true, {0x06, 0, 0x02, 0, 0x3F, 0}, show_disk_status},
    {"Iomega format status", 6, 0x40, true, {0x06, 0, 0x01, 0, 0x40, 0}, NULL},
    {"Error recovery settings", 6, 0x40, true, {0x1A, 0, 0x01, 0, 0x40, 0}, show_error_page},
    {"Error recovery settings, changeable", 6, 0x40, true, {0x1A, 0, 0x41, 0, 0x40, 0}, show_error_page_changeable},
    {"Iomega settings", 6, 0x40, true, {0x1A, 0, 0x2F, 0, 0x40, 0}, show_iomega_page},
    {"Iomega settings, changeable", 6, 0x40, true, {0x1A, 0, 0x6F, 0, 0x40, 0}, show_iomega_page_changeable},
    {"All settings pages", 6, 0xFF, true, {0x1A, 0, 0x3F, 0, 0xFF, 0}, show_page_list},
    {"Defect list", 10, 4, false, {0x37, 0, 0x1D, 0, 0, 0, 0, 0, 4, 0}, show_defect_length},
    {"Drive memory (READ BUFFER)", 10, 4, false, {0x3C, 0x03, 0, 0, 0, 0, 0, 0, 4, 0}, show_memory_size},
    {"Log pages", 10, 0x40, false, {0x4D, 0, 0x40, 0, 0, 0, 0, 0, 0x40, 0}, NULL},
    /* Last: a drive that sends data anyway ends the run. */
    {"Read with ECC (READ LONG)", 10, 0, false, {0x3E, 0, 0, 0, 0, 0, 0, 0, 0, 0}, NULL},
};

static uint8_t buf[0xFF];

static void show_answer(const query_t *q, const disk_result_t *r) {
    bool sense = r->err == DISK_SENSE;
    if (r->got > 0) { /* shown whatever the drive says about it */
        out_printf("%s: %u bytes\n", q->name, (unsigned)r->got);
        zip_dump("  ", buf, r->got);
        if (q->show && (r->err == DISK_OK || (sense && r->key == 1))) q->show(buf, r->got);
        if (r->err != DISK_OK) out_printf("  %s\n", zip_disk_error(r));
    } else if (r->err == DISK_OK) {
        out_printf("%s: supported\n", q->name);
    } else if (sense && r->key == 5 && r->asc == 0x20) {
        out_printf("%s: not supported\n", q->name);
    } else if (sense && r->key == 5 && r->asc == 0x24 && q->pages) {
        out_printf("%s: no such page\n", q->name);
    } else if (sense && r->key == 5 && r->asc >= 0x24 && r->asc <= 0x26) {
        out_printf("%s: supported, but refused this request (sense %X/%02X/%02X)\n", q->name, r->key, r->asc, r->ascq);
    } else {
        out_printf("%s: %s\n", q->name, zip_disk_error(r));
    }
}

static const char *link_text(ppa_err_t err) {
    if (err == PPA_TIMEOUT || err == PPA_NO_TARGET) return "no answer";
    if (err == PPA_OVERRUN) return "sent more data than asked for";
    return "stopped";
}

static const char *ask_all(uint8_t id, const uint8_t *inquiry) {
    (void)inquiry;
    const char *err;
    if (!zip_open_disk(id, &disk_blocks, &disk_block_size, &err)) return err;
    for (size_t i = 0; i < sizeof QUERIES / sizeof QUERIES[0]; i++) {
        const query_t *q = &QUERIES[i];
        disk_result_t r = disk_query(id, q->cdb, q->cdb_len, buf, q->cap);
        if (r.err == DISK_LINK) {
            out_printf("%s: %s\n", q->name, link_text(r.link));
            return zip_disk_error(&r);
        }
        leds_flash_read();
        show_answer(q, &r);
    }
    disk_result_t r = disk_test_ready(id); /* still working normally? */
    return r.err == DISK_OK ? NULL : zip_disk_error(&r);
}

const char *features_run(bool force) { return zip_session(force, ask_all, false); }
