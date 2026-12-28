/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FOX_LINEAR_H
#define FOX_LINEAR_H
#include "fox-block.h"

/* Both readers use E1's extent checks. No table creation or modification. */
static _Alignas(8) unsigned char table[65536];

static bool linear_super(int ctl, const char *name, dev_t dev, uint64_t sectors,
                         uint64_t capacity, int ro, unsigned *event)
{
    struct dm_ioctl *dm = init_request(table, sizeof(table), name);
    dm->flags = DM_STATUS_TABLE_FLAG | DM_NOFLUSH_FLAG;
    if (ioctl(ctl, DM_TABLE_STATUS, dm) || !active(dm, dev) ||
        strcmp(dm->name, name) || dm->data_size > sizeof(table) ||
        !dm->target_count || !!(dm->flags & DM_READONLY_FLAG) != ro)
        return false;

    size_t len = dm->data_size - dm->data_start, offset = 0;
    uint64_t mapped = 0;
    for (unsigned i = 0; i < dm->target_count; ++i) {
        if (offset > len || len - offset <= sizeof(struct dm_target_spec))
            return false;
        const struct dm_target_spec *s = (void *)(table + dm->data_start + offset);
        const char *params = (const char *)(s + 1);
        const char *end = memchr(params, 0, len - offset - sizeof(*s));
        if (!end || s->status || strncmp(s->target_type, "linear", sizeof(s->target_type)) ||
            s->sector_start != mapped || !s->length || s->length % 8 ||
            s->length > sectors - mapped || strncmp(params, "259:47 ", 7))
            return false;
        uint64_t start;
        if (!number(params + 7, &start) || start < 24 || start % 8 ||
            start > capacity || s->length > capacity - start)
            return false;
        mapped += s->length;
        /* For DM_TABLE_STATUS the offset is relative to the FIRST target. */
        offset = (offset + sizeof(*s) + (end - params) + 8) & ~(size_t)7;
        if (s->next != offset)
            return false;
    }
    *event = dm->event_nr;
    return mapped == sectors;
}
#endif
