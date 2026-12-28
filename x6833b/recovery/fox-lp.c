// SPDX-License-Identifier: GPL-2.0-only
/* X6833B recovery. Verify one already-open system_a or vendor_a descriptor.
 * The calling shell also checks the UFS path, partition identity and mounts.
 * No DM table changes, no reads of block contents and no writable block fd.
 */
#include "fox-linear.h"

static int fail(const char *why)
{
    puts(why);
    return 1;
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
