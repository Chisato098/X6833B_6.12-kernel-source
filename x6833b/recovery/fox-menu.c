// SPDX-License-Identifier: GPL-2.0-only
/* Extra entries for OrangeFox's primary fstab stream, after E1's checks.
 * Never mount anything, load drivers, create mappings, change block flags or
 * copy any text from a filesystem. Only inspect allowlisted LPs on slot A.
 */
#include "fox-linear.h"
#include <stddef.h>
#include <sys/statvfs.h>

enum fs { NONE, EROFS_FS, EXT4_FS };

static uint16_t le16(const unsigned char *b)
{
    return (uint16_t)b[0] | ((uint16_t)b[1] << 8);
}

static uint32_t le32(const unsigned char *b)
{
    return le16(b) | ((uint32_t)le16(b + 2) << 16);
}

/* Identify the filesystem from the first 4 KiB. Don't ask OrangeFox to
 * recover an ext4 journal or dispose of stale inodes during a size probe. */
static enum fs identify(int fd, uint64_t bytes)
{
    unsigned char block[4096];
    const unsigned char *s = block + 1024;
    if (bytes < sizeof(block) || bytes % sizeof(block) ||
        pread(fd, block, sizeof(block), 0) != sizeof(block))
        return NONE;
    if (le32(s) == 0xe0f5e1e2) {
        uint32_t blocks = le32(s + 36);
        if (s[12] == 12 && blocks && blocks <= bytes / 4096)
            return EROFS_FS;
        return NONE;
    }
    if (le16(s + 0x38) != 0xef53 || le16(s + 0x3a) != 1 ||
        le32(s + 0x18) != 2 || (le32(s + 0x60) & 4) ||
        (le32(s + 0x64) & 0x10000) || le32(s + 0xe8) ||
        !le32(s + 4) || le32(s + 4) > bytes / 4096 || le32(s + 0x150))
        return NONE;
    return EXT4_FS;
}

/* No 'logical' flag here: these are views of the active, already resolved
 * mappings. Re-resolving /vendor_root as vendor_root_a would be incorrect.
 * Also keep the new ext4 entries outside the GUI's Super RW toggle. */
static void entry(const char *node, const char *path, const char *display, enum fs type)
{
    if (type == NONE)
        return;
    printf("%s /%s %s ro,nosuid,nodev,noexec,noatime%s "
           "wait,ignoreblkid,canbewiped=0,backup=0,wipeingui=0,display=\"%s\"\n",
           node, path, type == EXT4_FS ? "ext4" : "erofs",
           type == EXT4_FS ? ",noload" : "", display);
}

static void logical(int ctl, uint64_t capacity, const char *base, const char *label)
{
    char name[64], node[64];
    const bool vendor = !strcmp(base, "vendor");
    snprintf(name, sizeof(name), "%s_a", base);
    struct dm_ioctl *dm = init_request(table, sizeof(table), name);
    dm->flags = DM_NOFLUSH_FLAG;
    /* DM_DEV_STATUS returns only the fixed prefix up to offsetof(data).
     * Full active-table checks belong to DM_TABLE_STATUS below. */
    if (ioctl(ctl, DM_DEV_STATUS, dm) || !dm->dev ||
        dm->data_size < offsetof(struct dm_ioctl, data) ||
        !(dm->flags & DM_ACTIVE_PRESENT_FLAG) || strcmp(dm->name, name))
        return;
    dev_t dev = dm->dev;
    snprintf(node, sizeof(node), "/dev/block/dm-%u", minor(dev));
    int fd = checked_node(node, S_IFBLK, dev, O_RDONLY);
    if (fd < 0)
        return;
    uint64_t bytes;
    int ro;
    unsigned before, after;
    if (block_info(fd, &bytes, &ro) && bytes && !(bytes % 4096) &&
        bytes / 512 <= capacity && (!vendor || ro == 1) &&
        linear_super(ctl, name, dev, bytes / 512, capacity, ro, &before)) {
        enum fs type = identify(fd, bytes);
        if ((!vendor || type == EROFS_FS) &&
            linear_super(ctl, name, dev, bytes / 512, capacity, ro, &after) && before == after)
#ifdef FOX_E3_STANDARD_PATHS
            entry(node, base, label, type);
#else
            entry(node, vendor ? "vendor_root" : base, label, type);
#endif
    }
    close(fd);
}

/* A second bind point can be toggled without unmounting either live OEM
 * path. The source already has ro,nodev,nosuid,noexec,noload via init. */
static void alias(const char *source, unsigned id, const char *dest, const char *label)
{
    struct stat st;
    struct statvfs vfs;
    if (lstat(source, &st) || !S_ISDIR(st.st_mode) || st.st_dev != makedev(259, id) ||
        statvfs(source, &vfs) || !(vfs.f_flag & ST_RDONLY))
        return;
#ifdef FOX_E3_STANDARD_PATHS
    char node[64];
    (void)dest;
    snprintf(node, sizeof(node), "/dev/block/sdc%u", id + 16);
    entry(node, source + 1, label, EXT4_FS);
#else
    printf("/%s ext4 %s flags=display=\"%s (RO)\";fsflags=ro,bind;ignoreblkid;"
            "canbewiped=0;backup=0;wipeingui=0\n", dest, source, label);
#endif
}

static void tranfs(void)
{
    const char *path = "/dev/block/sdc64";
    int fd = checked_node(path, S_IFBLK, makedev(259, 48), O_RDONLY);
    if (fd < 0)
        return;
    uint64_t bytes;
    int ro;
    if (block_info(fd, &bytes, &ro) && identify(fd, bytes) == EXT4_FS)
        entry(path, "tranfs", "Cache (TranFS)", EXT4_FS);
    close(fd);
}

int main(int argc, char **argv)
{
#ifdef FOX_E3_STANDARD_PATHS
    /* Never publish a /vendor menu entry in init's OEM service namespace. */
    struct stat own, init;
    if (stat("/proc/self/ns/mnt", &own) || stat("/proc/1/ns/mnt", &init) ||
        (own.st_dev == init.st_dev && own.st_ino == init.st_ino))
        return 1;
#endif
    static const char *const optional[] = {
        "tr_carrier", "tr_company", "tr_mi", "tr_overlayfs", "tr_preload", "tr_product",
        "tr_region", "tr_manifest", "tr_theme", "tr_misc", "tr_system"
    };
    if (argc != 2 || (strcmp(argv[1], "with-tranfs") && strcmp(argv[1], "no-tranfs")))
        return 1;
    int super = checked_node("/dev/block/sdc63", S_IFBLK, makedev(259, 47), O_RDONLY);
    int ctl = dm_control(), ro;
    uint64_t bytes;
    if (super < 0 || ctl < 0 || !block_info(super, &bytes, &ro) || bytes % 4096 ||
        bytes < (8ULL << 30) || bytes > (16ULL << 30))
        return 1;
    logical(ctl, bytes / 512, "vendor", "Vendor");
    logical(ctl, bytes / 512, "vendor_dlkm", "Vendor DLKM");
    logical(ctl, bytes / 512, "odm_dlkm", "ODM DLKM");
    alias("/metadata", 1, "metadata_ro", "Metadata");
#ifdef FOX_E3_STANDARD_PATHS
    /* OrangeFox Get_Root_Path truncates nested /mnt/vendor/persist to /mnt.
     * The E3 helper creates a namespace-local path alias to this root entry. */
    alias("/persist", 2, "persist", "Persist");
#else
    alias("/mnt/vendor/persist", 2, "persist_ro", "Persist");
#endif
    if (!strcmp(argv[1], "with-tranfs"))
        tranfs();
    for (size_t i = 0; i < sizeof(optional) / sizeof(optional[0]); ++i)
        logical(ctl, bytes / 512, optional[i], optional[i]);
    return fflush(stdout) == 0 && !ferror(stdout) ? 0 : 1;
}
