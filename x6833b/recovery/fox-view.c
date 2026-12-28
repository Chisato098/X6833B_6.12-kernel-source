// SPDX-License-Identifier: GPL-2.0-only
/* X6833B recovery only. Volatile 4 KiB snapshot of a read-only origin.
 * No persistent backing file, merge, discard pass-through, or origin writes.
 */
#define _GNU_SOURCE
#include "fox-block.h"
#include <linux/loop.h>
#include <linux/memfd.h>
#include <sys/mman.h>

#define COW_BYTES (256ULL << 20)
#define ORIGIN makedev(259, 49)
#define VIEW "/dev/block/fox-d-view"
#define NAME "fox_d_volatile"

static bool read_exact(const char *path, const char *expect, size_t len)
{
    char buf[80];
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return false;
    ssize_t n = read(fd, buf, sizeof(buf));
    close(fd);
    return n == (ssize_t)len && !memcmp(buf, expect, len);
}

static int make_cow(dev_t *dev)
{
    int ctrl = checked_node("/dev/loop-control", S_IFCHR, makedev(10, 237), O_RDWR);
    int ram = memfd_create("fox-d-ram", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    struct stat st;
    if (ctrl < 0 || ram < 0 || ftruncate(ram, COW_BYTES) ||
        fcntl(ram, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) ||
        fstat(ram, &st))
        return -1;

    for (int tries = 0; tries < 30; ++tries) {
        int idx = ioctl(ctrl, LOOP_CTL_GET_FREE);
        if (idx < 0 || idx > 255)
            return -1;
        char path[80], sys[80], pair[48];
        snprintf(path, sizeof(path), "/dev/block/loop%d", idx);
        snprintf(sys, sizeof(sys), "/sys/block/loop%d/dev", idx);
        int loop = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
        if (loop < 0 && errno == ENOENT) {
            /* ueventd may still be creating the first node beyond max_loop. */
            usleep(30000);
            continue;
        }
        struct stat ls;
        if (loop < 0 || fstat(loop, &ls) || !S_ISBLK(ls.st_mode) || major(ls.st_rdev) != 7)
            return -1;
        /* loop.max_part=7 gives loop1 dev 7:8. Never derive a minor from idx. */
        int n = snprintf(pair, sizeof(pair), "7:%u\n", minor(ls.st_rdev));
        if (n <= 0 || n >= (int)sizeof(pair) || !read_exact(sys, pair, n))
            return -1;
        struct loop_config cfg = { .fd = ram, .block_size = 4096,
                                   .info.lo_flags = LO_FLAGS_AUTOCLEAR };
        if (ioctl(loop, LOOP_CONFIGURE, &cfg)) {
            int err = errno;
            close(loop);
            if (err == EBUSY)
                continue;
            return -1;
        }
        struct loop_info64 info = {0};
        uint64_t bytes;
        int ro;
        if (ioctl(loop, LOOP_GET_STATUS64, &info) || info.lo_number != (unsigned)idx ||
            info.lo_inode != st.st_ino || info.lo_device != st.st_dev ||
            info.lo_offset || info.lo_sizelimit || !(info.lo_flags & LO_FLAGS_AUTOCLEAR) ||
            !block_info(loop, &bytes, &ro) || ro || bytes != COW_BYTES)
            return -1;
        *dev = ls.st_rdev;
        return loop; /* Keep the autoclear loop pinned until the table owns it. */
    }
    return -1;
}

static _Alignas(8) unsigned char buffer[4096];

static struct dm_ioctl *request(int ctl, unsigned long cmd, uint64_t bytes, dev_t cow)
{
    struct dm_ioctl *dm = init_request(buffer, sizeof(buffer), NAME);
    if (cmd == DM_TABLE_LOAD) {
        struct dm_target_spec *s = (void *)(dm + 1);
        char *args = (void *)(s + 1);
        dm->target_count = 1;
        s->length = bytes / 512;
        strlcpy(s->target_type, "snapshot", sizeof(s->target_type));
        int len = snprintf(args, 64, "259:49 7:%u N 8", minor(cow));
        if (len <= 0 || len >= 64)
            return NULL;
        s->next = (sizeof(*s) + len + 8) & ~7;
    }
    if (ioctl(ctl, cmd, dm) || (dm->flags & DM_BUFFER_FULL_FLAG) || strcmp(dm->name, NAME))
        return NULL;
    return dm;
}

static bool verify_deps(int ctl, dev_t mapped, dev_t cow)
{
    struct dm_ioctl *dm = request(ctl, DM_TABLE_DEPS, 0, 0);
    if (!dm || !active(dm, mapped) || dm->target_count != 1 ||
        (dm->flags & DM_READONLY_FLAG) || dm->data_size > sizeof(buffer) ||
        dm->data_size < sizeof(*dm) + sizeof(struct dm_target_deps) + 2 * sizeof(__u64))
        return false;
    struct dm_target_deps *d = (void *)(dm + 1);
    return d->count == 2 && ((d->dev[0] == ORIGIN && d->dev[1] == cow) ||
                            (d->dev[1] == ORIGIN && d->dev[0] == cow));
}

int main(void)
{
    static const char compat[] = "mediatek,MT6789";
    if (!read_exact("/sys/firmware/devicetree/base/compatible", compat, sizeof(compat)) ||
        !read_exact("/sys/class/block/sdc65/partition", "65\n", 3) ||
        !read_exact("/sys/class/block/sdc65/dev", "259:49\n", 7))
        return 10;
    int origin = checked_node("/dev/block/sdc65", S_IFBLK, ORIGIN, O_RDONLY);
    uint64_t bytes, view_size;
    int ro;
    if (origin < 0 || !block_info(origin, &bytes, &ro) || ro != 1 ||
        bytes < (40ULL << 30) || bytes > (256ULL << 30) || bytes % 4096)
        return 11;
    int ctl = dm_control();
    if (ctl < 0)
        return 12;
    dev_t cow;
    if (make_cow(&cow) < 0)
        return 13;
    struct dm_ioctl *dm = request(ctl, DM_DEV_CREATE, 0, 0);
    if (!dm)
        return 14;
    dev_t mapped = dm->dev;
    int result = 15;
    if (!major(mapped) || !request(ctl, DM_TABLE_LOAD, bytes, cow) ||
        !request(ctl, DM_DEV_SUSPEND, 0, 0) || !verify_deps(ctl, mapped, cow))
        goto remove;
    result = 16;
    if (mknod(VIEW, S_IFBLK | 0600, mapped))
        goto remove;
    int view = checked_node(VIEW, S_IFBLK, mapped, O_RDONLY);
    if (view >= 0 && block_info(view, &view_size, &ro) && !ro && view_size == bytes &&
        !ioctl(origin, BLKROGET, &ro) && ro == 1)
        return 0;
    if (view >= 0)
        close(view);
    unlink(VIEW);
remove:
    request(ctl, DM_DEV_REMOVE, 0, 0);
    return result;
}
