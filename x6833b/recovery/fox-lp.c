// SPDX-License-Identifier: GPL-2.0-only
/* X6833B recovery. Verify one already-open system_a or vendor_a descriptor.
 * The calling shell also checks the UFS path, partition identity and mounts.
 * No DM table changes, no reads of block contents and no writable block fd.
 */
#include "fox-block.h"

static _Alignas(8) unsigned char table[65536];

static int fail(const char *why)
{
    puts(why);
    return 1;
}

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

int main(int argc, char **argv)
{
    /* fox-lp check|protect system_a|vendor_a diskseq sectors super-sectors */
    uint64_t seq, sectors, capacity, bytes, diskseq;
    struct stat st;
    int ro, super_ro;
    unsigned event;

    if (argc != 6 || (strcmp(argv[1], "protect") && strcmp(argv[1], "check")) ||
        (strcmp(argv[2], "system_a") && strcmp(argv[2], "vendor_a")) ||
        !number(argv[3], &seq) || !seq || !number(argv[4], &sectors) ||
        !number(argv[5], &capacity))
        return fail("arguments");
    if (capacity < (8ULL << 21) || capacity > (16ULL << 21) || capacity % 8 ||
        !sectors || sectors > capacity || sectors % 8)
        return fail("super-size");

    int super = checked_node("/dev/block/sdc63", S_IFBLK, makedev(259, 47), O_RDONLY);
    if (super < 0 || !block_info(super, &bytes, &super_ro) || bytes != capacity * 512)
        return fail("super-device");
    if (fstat(STDIN_FILENO, &st) || !S_ISBLK(st.st_mode) ||
        (fcntl(STDIN_FILENO, F_GETFL) & O_ACCMODE) != O_RDONLY ||
        !block_info(STDIN_FILENO, &bytes, &ro) || bytes != sectors * 512 ||
        ioctl(STDIN_FILENO, BLKGETDISKSEQ, &diskseq) || diskseq != seq)
        return fail("descriptor");

    int ctl = dm_control();
    if (ctl < 0)
        return fail("control");
    if (!linear_super(ctl, argv[2], st.st_rdev, sectors, capacity, ro, &event))
        return fail("linear");
    if (!ro) {
        /* Only the recovery startup caller asks for this. The effect is
         * transient and applies solely to the verified logical disk. Never
         * set super, another slave, or any device to read-write. */
        if (strcmp(argv[1], "protect"))
            return fail("writable");
        int one = 1;
        unsigned after;
        if (ioctl(STDIN_FILENO, BLKROSET, &one) || ioctl(STDIN_FILENO, BLKROGET, &ro) ||
            ro != 1 || !linear_super(ctl, argv[2], st.st_rdev, sectors, capacity, ro, &after) ||
            event != after)
            return fail("protect");
    }
    /* For equality checks only; never output partition data, paths or hashes. */
    printf("%u:%" PRIu64 "\n", event, capacity);
    return 0;
}
