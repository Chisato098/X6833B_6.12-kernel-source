/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FOX_BLOCK_H
#define FOX_BLOCK_H

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/dm-ioctl.h>
#include <linux/fs.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static inline bool number(const char *s, uint64_t *value)
{
    char *end;
    if (*s < '0' || *s > '9')
        return false;
    errno = 0;
    *value = strtoull(s, &end, 10);
    return !errno && !*end;
}

static inline int checked_node(const char *path, mode_t type, dev_t dev, int mode)
{
    struct stat st;
    int fd = open(path, mode | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0 && (fstat(fd, &st) || (st.st_mode & S_IFMT) != type || st.st_rdev != dev)) {
        close(fd);
        return -1;
    }
    return fd;
}

static inline bool block_info(int fd, uint64_t *bytes, int *ro)
{
    int logical;
    return !ioctl(fd, BLKGETSIZE64, bytes) && !ioctl(fd, BLKSSZGET, &logical) &&
           logical == 4096 && !ioctl(fd, BLKROGET, ro);
}

static inline int dm_control(void)
{
    return checked_node("/dev/device-mapper", S_IFCHR, makedev(10, 236), O_RDWR);
}

static inline struct dm_ioctl *init_request(void *mem, size_t len, const char *name)
{
    struct dm_ioctl *dm = mem;
    memset(mem, 0, len);
    dm->version[0] = DM_VERSION_MAJOR;
    dm->data_size = len;
    dm->data_start = sizeof(*dm);
    strlcpy(dm->name, name, sizeof(dm->name));
    return dm;
}

static inline bool active(const struct dm_ioctl *dm, dev_t dev)
{
    unsigned bad = DM_SUSPEND_FLAG | DM_INTERNAL_SUSPEND_FLAG | DM_INACTIVE_PRESENT_FLAG |
                   DM_BUFFER_FULL_FLAG | DM_DEFERRED_REMOVE;
    return dm->dev == dev && !(dm->flags & bad) && (dm->flags & DM_ACTIVE_PRESENT_FLAG) &&
           dm->data_start == sizeof(*dm) && dm->data_size >= dm->data_start;
}
#endif
