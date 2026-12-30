// SPDX-License-Identifier: GPL-2.0-only
/* Only run inside the diskless virt guest, on its dedicated tmpfs loop. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/f2fs.h>
#include <linux/fs.h>
#include <linux/magic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/vfs.h>
#include <unistd.h>

#define CHUNK 65536
#define CHUNKS 256

static void check(int ok, int line)
{
	if (!ok) {
		fprintf(stderr, "GC-FAIL:%d errno=%d\n", line, errno);
		exit(1);
	}
}

#define CHECK(expr) check(!!(expr), __LINE__)

static void guard(const char *path, const char *expected)
{
	char tmp[128] = {};
	int fd = open(path, O_RDONLY);

	CHECK(fd >= 0 && read(fd, tmp, sizeof(tmp) - 1) > 0);
	CHECK(!strcmp(tmp, expected));
	CHECK(!close(fd));
}

static void fill(int fd, int update)
{
	unsigned char buf[CHUNK];
	int i;

	for (i = 0; i < CHUNKS; i += update ? 2 : 1) {
		memset(buf, i ^ (update ? 0xa5 : 0), CHUNK);
		CHECK(pwrite(fd, buf, CHUNK, i * CHUNK) == CHUNK);
	}
	CHECK(!fsync(fd) && !syncfs(fd));
}

int main(int argc, char **argv)
{
	struct fstrim_range trim = { .len = UINT64_MAX, .minlen = 4096 };
	unsigned char buf[CHUNK], expected[CHUNK];
	struct statfs fs;
	struct stat st;
	unsigned int sync_gc = 1;
	int dir, fd, i, create;

	CHECK(argc == 2 && (!strcmp(argv[1], "create") || !strcmp(argv[1], "verify")));
	create = !strcmp(argv[1], "create");
	guard("/proc/device-tree/model", "linux,dummy-virt");
	guard("/sys/block/loop0/loop/backing_file", "/tmp/gc-sample\n");
	CHECK(!statfs("/tmp/gc-sample", &fs) && fs.f_type == TMPFS_MAGIC);
	dir = open("/data", O_DIRECTORY | O_NOFOLLOW | O_RDONLY);
	CHECK(dir >= 0 && !fstatfs(dir, &fs) && fs.f_type == F2FS_SUPER_MAGIC);
	CHECK(!fstat(dir, &st) && st.st_dev == makedev(7, 0));
	fd = openat(dir, "gc-data", O_NOFOLLOW | (create ? O_CREAT | O_EXCL | O_RDWR : O_RDONLY),
		    0600);
	CHECK(fd >= 0);
	if (create) {
		fill(fd, 0);
		fill(fd, 1);
		CHECK(!ioctl(dir, F2FS_IOC_GARBAGE_COLLECT, &sync_gc));
		CHECK(!ioctl(dir, F2FS_IOC_WRITE_CHECKPOINT));
		CHECK(!ioctl(dir, FITRIM, &trim) && trim.len);
		printf("GC-TRIM:%llu\n", (unsigned long long)trim.len);
	}
	CHECK(!fstat(fd, &st) && st.st_size == CHUNK * CHUNKS);
	for (i = 0; i < CHUNKS; i++) {
		memset(expected, i ^ (i % 2 ? 0 : 0xa5), CHUNK);
		CHECK(pread(fd, buf, CHUNK, i * CHUNK) == CHUNK);
		CHECK(!memcmp(buf, expected, CHUNK));
	}
	CHECK(!close(fd) && !close(dir));
	printf("GC-DATA:%s %d\n", argv[1], CHUNK * CHUNKS);
	return 0;
}
