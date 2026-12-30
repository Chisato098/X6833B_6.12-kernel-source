// SPDX-License-Identifier: GPL-2.0-only
/* Verify the guest's read-only vendor_dlkm mount and its entire module directory. */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/xattr.h>
#include <unistd.h>

static int check(const char *path, mode_t mode)
{
	static const char context[] = "u:object_r:vendor_file:s0";
	char label[256] = {};
	struct stat st;
	ssize_t n;

	if (lstat(path, &st) || st.st_uid || st.st_gid || st.st_mode != mode) {
		fprintf(stderr, "metadata mismatch %s\n", path);
		return 1;
	}
	n = lgetxattr(path, "security.selinux", label, sizeof(label));
	/* EROFS may store the exact bytes, ext4 often includes the terminal NUL. */
	if ((n != sizeof(context) - 1 && n != sizeof(context)) ||
	    memcmp(label, context, n)) {
		fprintf(stderr, "label mismatch %s (%zd, %d) %.128s\n", path, n, errno, label);
		return 1;
	}
	return 0;
}

int check_filesystem(const char *root, int expected)
{
	struct statvfs fs;
	struct dirent *e;
	int count = 0;
	DIR *dir;

    if (chdir(root) || statvfs(".", &fs) ||
	    !(fs.f_flag & ST_RDONLY) || fs.f_bsize != 4096 ||
	    check(".", S_IFDIR | 0755) || check("lib", S_IFDIR | 0755) ||
	    check("lib/modules", S_IFDIR | 0755) || chdir("lib/modules"))
		return 1;
	dir = opendir(".");
	if (!dir)
		return 1;
	while ((e = readdir(dir))) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		if (check(e->d_name, S_IFREG | 0644))
			return 1;
		count++;
	}
	closedir(dir);
    if (count != expected)
		return 1;
	printf("FS-PASS %d files, 3 directories, mode, owner, SELinux, ro\n", count);
    return 0;
}

#ifndef DLKM_PROBE
int main(int argc, char **argv)
{
    return argc != 2 || check_filesystem("/vendor_dlkm", atoi(argv[1]));
}
#endif
