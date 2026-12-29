// SPDX-License-Identifier: GPL-2.0-only
/* E3 mount isolation. No block-device writes or OEM-service changes.
 * Fixed executable entry points only; requires the existing recovery root user.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/mount.h>
#include <sched.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/system_properties.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static bool property_is(const char *key, const char *expected)
{
    char value[PROP_VALUE_MAX];
    return __system_property_get(key, value) > 0 && !strcmp(value, expected);
}

static bool same_file(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static bool is_private(void)
{
    struct stat own, init;
    return !stat("/proc/self/ns/mnt", &own) && !stat("/proc/1/ns/mnt", &init) &&
           !same_file(&own, &init);
}

static int enter_recovery(void)
{
    char value[PROP_VALUE_MAX], current[PROP_VALUE_MAX], path[80];
    struct stat expected, actual, before, target;
    char *end;
    if (!property_is("init.svc.recovery", "running") ||
        __system_property_get("init.svc_debug_pid.recovery", value) <= 0 ||
        !value[0] || value[0] == '0' || strspn(value, "0123456789") != strlen(value))
        return -1;
    errno = 0;
    long pid = strtol(value, &end, 10);
    if (errno || *end || pid <= 1 || pid > INT_MAX || stat("/system/bin/recovery", &expected))
        return -1;
    snprintf(path, sizeof(path), "/proc/%ld/exe", pid);
    int exe = open(path, O_PATH | O_CLOEXEC);
    if (exe < 0)
        return -1;
    bool matches = !fstat(exe, &actual) && same_file(&expected, &actual);
    close(exe);
    if (!matches)
        return -1;
    snprintf(path, sizeof(path), "/proc/%ld/ns/mnt", pid);
    int ns = open(path, O_RDONLY | O_CLOEXEC);
    if (ns < 0)
        return -1;
    int ret = -1;
    if (!stat("/proc/1/ns/mnt", &before) && !fstat(ns, &target) &&
        !same_file(&before, &target) &&
        __system_property_get("init.svc_debug_pid.recovery", current) > 0 &&
        !strcmp(value, current) && !setns(ns, CLONE_NEWNS) && is_private() &&
        !mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL))
        ret = 0;
    close(ns);
    return ret;
}

static int readonly_directory(const char *path, unsigned minor_id)
{
    struct stat st;
    struct statvfs vfs;
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return -1;
    if (fstat(fd, &st) || st.st_dev != makedev(259, minor_id) ||
        fstatvfs(fd, &vfs) || !(vfs.f_flag & ST_RDONLY)) {
        close(fd);
        return -1;
    }
    return fd;
}

static int prepare(void)
{
    /* Open the existing, protected OEM mounts BEFORE changing namespaces. */
    static const char *const paths[] = {"/metadata", "/mnt/vendor/persist"};
    static const char *const targets[] = {"/metadata", "/persist"};
    int fds[2] = {-1, -1}, trees[2] = {-1, -1}, ret = -1;
    for (unsigned i = 0; i < 2; ++i) {
        fds[i] = readonly_directory(paths[i], i + 1);
        if (fds[i] < 0)
            goto out;
        /* Plain bind cannot import a mount from another namespace. Clone a
         * detached, still-read-only mount before setns, then attach that clone.
         */
        trees[i] = syscall(__NR_open_tree, fds[i], "",
                           OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC | AT_EMPTY_PATH);
        if (trees[i] < 0)
            goto out;
    }
    if (enter_recovery())
        goto out;
    /* Only add a RAM directory, never replace a symlink or an existing mount.
     * Refuse accidental inherited mounts and duplicate preparation as well. */
    if (mkdir("/persist", 0700) && errno != EEXIST)
        goto out;
    struct stat root;
    if (stat("/", &root))
        goto out;
    for (unsigned i = 0; i < 2; ++i) {
        struct stat st;
        if (lstat(targets[i], &st) || !S_ISDIR(st.st_mode) || st.st_dev != root.st_dev)
            goto out;
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (syscall(__NR_move_mount, trees[i], "", AT_FDCWD, targets[i],
                    MOVE_MOUNT_F_EMPTY_PATH) ||
            mount(NULL, targets[i], NULL, MS_PRIVATE, NULL))
            goto out;
        int check = readonly_directory(targets[i], i + 1);
        if (check < 0)
            goto out;
        close(check);
    }
    /* GUI path lookup only handles top-level mountpoints. Keep the stock ROM
     * nested spelling as a file-access alias, without changing init's shared
     * /mnt directory entries or either original OEM mount. */
    if (mount("tmpfs", "/mnt/vendor", "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC,
              "mode=0700,size=64k") ||
        symlink("/persist", "/mnt/vendor/persist"))
        goto out;
    ret = 0;
out:
    for (unsigned i = 0; i < 2; ++i) {
        if (fds[i] >= 0)
            close(fds[i]);
        if (trees[i] >= 0)
            close(trees[i]);
    }
    return ret;
}

int main(int argc, char **argv)
{
    if (argc < 2 || geteuid() || !property_is("ro.bootmode", "recovery") ||
        !property_is("ro.boot.slot_suffix", "_a") ||
        !property_is("ro.product.board", "X6833B"))
        return 1;
    if (!strcmp(argv[1], "recovery") && argc == 2) {
        if (unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) ||
            !is_private())
            return 1;
        char *const command[] = {"/system/bin/recovery", NULL};
        execv(command[0], command);
    } else if (!strcmp(argv[1], "prepare") && argc == 2) {
        return prepare() ? 1 : 0;
    } else if (!strcmp(argv[1], "publish") && argc == 3 &&
               (!strcmp(argv[2], "with-tranfs") || !strcmp(argv[2], "no-tranfs"))) {
        /* Production and disposable tests use this same one-shot operation.
         * No menu is published unless both protected mounts were transferred.
         */
        if (prepare())
            return 1;
        char *const command[] = {"/fox-menu", argv[2], NULL};
        execv(command[0], command);
    } else if (!strcmp(argv[1], "menu") && argc == 3 &&
               (!strcmp(argv[2], "with-tranfs") || !strcmp(argv[2], "no-tranfs"))) {
        if (enter_recovery())
            return 1;
        char *const command[] = {"/fox-menu", argv[2], NULL};
        execv(command[0], command);
    } else if (!strcmp(argv[1], "shell")) {
        if (enter_recovery())
            return 1;
        argv[1] = "/system/bin/sh";
        execv(argv[1], argv + 1);
    }
    return 1;
}
