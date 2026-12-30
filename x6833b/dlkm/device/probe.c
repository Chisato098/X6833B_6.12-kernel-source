// SPDX-License-Identifier: GPL-2.0-only
/* Check a RAM-backed image. Only --modul requests the five library load tests. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/loop.h>
#include <linux/magic.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <linux/fs.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysmacros.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define FLAGS (LO_FLAGS_READ_ONLY | LO_FLAGS_AUTOCLEAR)
#define MOUNT_FLAGS (MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC)
#define FILE_BYTES 37847040

int check_filesystem(const char *root, int expected);

static int fail(const char *what)
{
	fprintf(stderr, "STOP=%s errno=%d\n", what, errno);
	return 1;
}

static int in_ram(int fd)
{
	struct statfs fs;
	return !fstatfs(fd, &fs) && (fs.f_type == RAMFS_MAGIC || fs.f_type == TMPFS_MAGIC);
}

static int attach(int file, const struct stat *st, char *path, size_t size)
{
	int control = open("/dev/loop-control", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	struct stat node;
	if (control < 0 || fstat(control, &node) || !S_ISCHR(node.st_mode) ||
	    node.st_rdev != makedev(10, 237))
		return -1;
	for (int attempt = 0; attempt < 20; attempt++) {
		int idx = ioctl(control, LOOP_CTL_GET_FREE);
		if (idx < 0 || idx > 255)
			return -1;
		snprintf(path, size, "/dev/block/loop%d", idx);
		int loop = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
		if (loop < 0 && errno == ENOENT) {
			usleep(25000);
			continue;
		}
		if (loop < 0 || fstat(loop, &node) || !S_ISBLK(node.st_mode) || major(node.st_rdev) != 7)
			return -1;
		/* Android can use loop.max_part=7, so the minor is not the index. */
		char dev[80], buf[32], pair[32];
		snprintf(dev, sizeof(dev), "/sys/block/loop%d/dev", idx);
		int fd = open(dev, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
		int len = snprintf(pair, sizeof(pair), "7:%u\n", minor(node.st_rdev));
		if (fd < 0 || read(fd, buf, sizeof(buf)) != len || memcmp(buf, pair, len))
			return -1;
		close(fd);
		struct loop_config cfg = { .fd = file, .block_size = 4096, .info.lo_flags = FLAGS };
		if (ioctl(loop, LOOP_CONFIGURE, &cfg)) {
			int err = errno;
			close(loop);
			if (err == EBUSY)
				continue;
			errno = err;
			return -1;
		}
		struct loop_info64 info = {0};
		uint64_t bytes;
		int ro;
		if (ioctl(loop, LOOP_GET_STATUS64, &info) || info.lo_number != (unsigned)idx ||
		    info.lo_inode != st->st_ino || info.lo_device != st->st_dev ||
		    info.lo_offset || info.lo_sizelimit || (info.lo_flags & FLAGS) != FLAGS ||
		    ioctl(loop, BLKGETSIZE64, &bytes) || bytes != FILE_BYTES ||
		    ioctl(loop, BLKROGET, &ro) || ro != 1)
			return -1;
		close(control);
		return loop;
	}
	return -1;
}

/* After the SHA checks, run the real TEST9 libmodprobe in show-depends mode.
 * The expected output is derived independently from modules.dep/softdep by
 * package.py. It includes the paths and the exact order of every dependency.
 */
static int inspect(int dependencies)
{
	pid_t pid = fork();
	if (!pid) {
		if (dependencies) {
			execl("/system/bin/sh", "sh", "-c",
			      "set -o pipefail; export LC_ALL=C; set -- *.ko; "
			      "[ \"$#\" = 158 ] || exit 1; "
			      "r=$(/system/bin/modprobe -D -d . \"$@\" | /system/bin/sha256sum) || exit 1; "
			      "[ \"${r%% *}\" = 5392ec9171a1db5fb679531d205f2fb1398d975332a5dadde8ab00e0fb9aaeb9 ]",
			      NULL);
			_exit(3);
		}
		int fd = open("/dev/null", O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
		if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0)
			_exit(2);
		execl("/system/bin/sh", "sh", "-c",
		      "s=$(/system/bin/sha256sum ../../../payload.sha256) || exit 1; "
		      "[ \"${s%% *}\" = 2a1dc75427b544f360148b042d8a876e772b81bef0877d9c0d1799251a26d18e ] || exit 1; "
		      "exec /system/bin/sha256sum -c ../../../payload.sha256", NULL);
		_exit(3);
	}
	int status;
	return pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status);
}

/* This list is fixed at build time. All five objects have no init/exit
 * functions, bus aliases or constructors. The final two exercise a real
 * provider/consumer pair. Never remove any module present before our test.
 */
static const struct library {
	const char *file, *name, *id;
} libraries[] = {
	{ "mii.ko", "mii", "28969bc16df19954588215587e35d6e5c9340e0a" },
	{ "trancam_driver_elapsedtime.ko", "trancam_driver_elapsedtime", "f23e0c5f2a690f683505c6f3313c0cc20d2c528a" },
	{ "mtk-vcodec-common.ko", "mtk_vcodec_common", "ee0bdee9d0683aa12df0a2aba559d94b0ba20975" },
	{ "mtk_cm_ipi_legacy_v1.ko", "mtk_cm_ipi_legacy_v1", "27c307a67a6d93a0fcb6ad4726952bbf6311b921" },
	{ "mtk_cm_mgr_legacy_v1.ko", "mtk_cm_mgr_legacy_v1", "4a114a5c02b97debf0fa7bf458d28e25fbec731f" },
};

static int absent(const struct library *mod)
{
	char path[128];
	struct stat st;

	snprintf(path, sizeof(path), "/sys/module/%s", mod->name);
	return lstat(path, &st) < 0 && errno == ENOENT;
}

static int live(const struct library *mod)
{
	char path[128], state[12], hex[41];
	unsigned char note[37];
	int fd;
	ssize_t n;

	snprintf(path, sizeof(path), "/sys/module/%s/initstate", mod->name);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	n = read(fd, state, sizeof(state));
	close(fd);
	if (n != 5 || memcmp(state, "live\n", 5))
		return 0;
	snprintf(path, sizeof(path), "/sys/module/%s/notes/.note.gnu.build-id", mod->name);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	n = read(fd, note, sizeof(note));
	close(fd);
	if (n != 36 || memcmp(note, "\004\0\0\0\024\0\0\0\003\0\0\0GNU\0", 16))
		return 0;
	for (int i = 0; i < 20; i++)
		snprintf(hex + 2 * i, 3, "%02x", note[16 + i]);
	return !strcmp(hex, mod->id);
}

static int test_libraries(void)
{
	const size_t count = sizeof(libraries) / sizeof(libraries[0]);
	size_t loaded = 0;
	sigset_t mask, saved;
	int ok = 1;

	for (size_t i = 0; i < count; i++) {
		if (!absent(&libraries[i])) {
			fprintf(stderr, "STOP=already_loaded:%s\n", libraries[i].name);
			return 0;
		}
	}
	/* Finish cleanup on an ADB disconnect. No forced insertion or removal. */
	sigemptyset(&mask);
	sigaddset(&mask, SIGINT);
	sigaddset(&mask, SIGTERM);
	sigaddset(&mask, SIGHUP);
	sigaddset(&mask, SIGPIPE);
	if (sigprocmask(SIG_BLOCK, &mask, &saved))
		return 0;
	for (size_t i = 0; i < count; i++) {
		const struct library *mod = &libraries[i];
		int fd = open(mod->file, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);

		if (fd < 0 || syscall(SYS_finit_module, fd, "", 0)) {
			ok = 0;
			fprintf(stderr, "STOP=load:%s errno=%d\n", mod->name, errno);
			if (fd >= 0)
				close(fd);
			break;
		}
		close(fd);
		loaded++;
		if (!live(mod)) {
			ok = 0;
			fprintf(stderr, "STOP=identity:%s\n", mod->name);
			break;
		}
		printf("module_live=%s\n", mod->name);
	}
	while (loaded) {
		const struct library *mod = &libraries[--loaded];

		if (!live(mod) || syscall(SYS_delete_module, mod->name, O_NONBLOCK) || !absent(mod)) {
			fprintf(stderr, "STOP=unload:%s errno=%d\n", mod->name, errno);
			ok = 0;
		} else {
			printf("module_removed=%s\n", mod->name);
		}
	}
	if (sigprocmask(SIG_SETMASK, &saved, NULL))
		return 0;
	return ok;
}

int main(int argc, char **argv)
{
	struct stat st;
	char path[64];
	int modules = argc == 2 && !strcmp(argv[1], "--modul");
	if (argc != 1 && !modules)
		return 2;
	/* Keep our directory FD in the new namespace too: an FD opened before
	 * unshare would make fchdir() return to the original mount tree.
	 */
	if (getuid() || unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL))
		return fail("mount_namespace");
	int dir = open(".", O_DIRECTORY | O_CLOEXEC | O_RDONLY);
	int file = open("vendor_dlkm.test", O_NOFOLLOW | O_RDONLY | O_CLOEXEC);
	if (dir < 0 || !in_ram(dir) || fstat(dir, &st) || st.st_uid ||
	    (st.st_mode & 0077) || file < 0 || !in_ram(file) || fstat(file, &st) ||
	    !S_ISREG(st.st_mode) || st.st_size != FILE_BYTES || st.st_uid || st.st_nlink != 1)
		return fail("ram_input");
	int loop = attach(file, &st, path, sizeof(path));
	if (loop < 0)
		return fail("loop_readonly");
	if (mkdir("root", 0700))
		return fail("mount_directory");
	/* Resolve via the pinned file descriptor, never a partition by name. */
	snprintf(path, sizeof(path), "/proc/self/fd/%d", loop);
	if (mount(path, "root", "erofs", MOUNT_FLAGS, NULL)) {
		int err = errno;
		rmdir("root");
		errno = err;
		return fail("erofs_readonly");
	}
	int ok = !check_filesystem("root", DLKM_FILES) && inspect(0);
	if (ok) {
		ok = inspect(1);
		if (ok)
			puts("INDEX-PASS 158 modprobe -D");
		else
			fputs("STOP=dependencies\n", stderr);
	}
	if (ok && modules)
		ok = test_libraries();
	if (fchdir(dir) || umount2("root", UMOUNT_NOFOLLOW) || rmdir("root"))
		return fail("private_unmount");
	/* LO_FLAGS_AUTOCLEAR releases only the loop allocated for this file. */
	if (close(loop) || close(file) || close(dir))
		return fail("loop_close");
	if (!ok)
		return fail("payload");
	printf("PAYLOAD-PASS %u SHA256, private mount removed\n", DLKM_FILES);
	if (modules)
		puts("MODULES-PASS 5 loaded and removed");
	return 0;
}
