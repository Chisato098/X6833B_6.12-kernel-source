// SPDX-License-Identifier: GPL-2.0-only
/* Actual CDC ACM/g_serial and SCSI mass-storage I/O in the guarded RAM guest. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* Static Bionic's arm64 TLS ABI requires a 64-byte-aligned TLS segment. */
static __thread unsigned int cases __attribute__((aligned(64)));

static void check(int value, const char *what)
{
	cases++;
	if (!value) {
		fprintf(stderr, "META-IO FAIL %s errno=%d\n", what, errno);
		exit(1);
	}
}

static uint64_t now_ms(void)
{
	struct timespec ts;

	check(!clock_gettime(CLOCK_MONOTONIC, &ts), "clock");
	return ts.tv_sec * 1000ULL + ts.tv_nsec / 1000000;
}

static void guard(void)
{
	char model[64] = { 0 };
	int fd = open("/proc/device-tree/model", O_RDONLY | O_CLOEXEC);

	check(fd >= 0, "model fd");
	check(read(fd, model, sizeof(model) - 1) > 0, "model read");
	close(fd);
	check(!strcmp(model, "linux,dummy-virt"), "QEMU model");
	check(!access("/proc/device-tree/usb-meta-fixture", F_OK), "fixture marker");
}

static void pattern(unsigned char *buf, size_t size, unsigned int seed)
{
	/* Address-test bytes, including NUL/control characters, not firmware. */
	for (size_t i = 0; i < size; i++)
		buf[i] = (i * 131U + seed * 17U + (i >> 7)) & 255;
}

static int tty(const char *name)
{
	struct termios settings;
	int fd = open(name, O_RDWR | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);

	check(fd >= 0, name);
	check(!tcgetattr(fd, &settings), "tcgetattr");
	cfmakeraw(&settings);
	settings.c_cflag |= CLOCAL | CREAD;
	settings.c_cc[VMIN] = 1;
	settings.c_cc[VTIME] = 0;
	check(!cfsetispeed(&settings, B115200), "input speed");
	check(!cfsetospeed(&settings, B115200), "output speed");
	check(!tcsetattr(fd, TCSANOW, &settings), "tcsetattr");
	check(!tcflush(fd, TCIOFLUSH), "tcflush");
	return fd;
}

static void transfer(int writer, int reader, size_t size, unsigned int seed)
{
	unsigned char input[16384], output[16384];
	size_t written = 0, received = 0;
	uint64_t deadline = now_ms() + 5000;

	check(size <= sizeof(input), "buffer size");
	pattern(input, size, seed);
	memset(output, 0xa5, size);
	while (received < size) {
		struct pollfd fds[2] = {
			{ .fd = writer, .events = written < size ? POLLOUT : 0 },
			{ .fd = reader, .events = POLLIN },
		};
		ssize_t ret;

		check(now_ms() < deadline, "TTY transfer deadline");
		ret = poll(fds, 2, 100);
		check(ret >= 0 || errno == EINTR, "poll");
		if (ret < 0)
			continue;
		check(!((fds[0].revents | fds[1].revents) & (POLLERR | POLLHUP | POLLNVAL)), "TTY connected");
		if (fds[0].revents & POLLOUT) {
			ret = write(writer, input + written, size - written);
			check(ret > 0 || (ret < 0 && (errno == EAGAIN || errno == EINTR)), "TTY write");
			if (ret > 0)
				written += ret;
		}
		if (fds[1].revents & POLLIN) {
			ret = read(reader, output + received, size - received);
			check(ret > 0 || (ret < 0 && (errno == EAGAIN || errno == EINTR)), "TTY read");
			if (ret > 0)
				received += ret;
		}
	}
	check(written == size && !memcmp(input, output, size), "exact TTY payload");
}

static void tty_test(const char *host, const char *gadget)
{
	static const size_t sizes[] = { 1, 2, 63, 64, 65, 255, 512, 1024, 4096, 8193, 16384 };
	int h = tty(host), g = tty(gadget);

	for (unsigned int i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
		transfer(h, g, sizes[i], i);
		transfer(g, h, sizes[i], i + 31);
	}
	check(!close(g), "gadget close");
	check(!close(h), "host close");
	printf("META-IO tty=%s:%s cases=%u result=0\n", host, gadget, cases);
}

static void block_test(const char *device, const char *backing)
{
	unsigned char *a = NULL, *b = NULL;
	struct statfs fs;
	char link[512];
	uint64_t size = 0;
	int host, file;
	const off_t offset = 16384;
	const size_t count = 4096;

	check(!strcmp(device, "/dev/block/sda"), "test block path");
	check(realpath("/sys/class/block/sda/device", link) && strstr(link, "dummy_hcd"), "RAM-only SCSI provider");
	file = open(backing, O_RDWR | O_CLOEXEC);
	check(file >= 0, "RAM backing fd");
	check(!fstatfs(file, &fs) && (fs.f_type == 0x01021994 || fs.f_type == 0x858458f6), "tmpfs/ramfs backing");
	host = open(device, O_RDWR | O_DIRECT | O_SYNC | O_CLOEXEC);
	check(host >= 0, "USB SCSI block fd");
	check(!ioctl(host, BLKGETSIZE64, &size) && size >= 1048576, "USB SCSI capacity");
	check(!posix_memalign((void **)&a, 4096, count), "aligned input");
	check(!posix_memalign((void **)&b, 4096, count), "aligned output");
	for (unsigned int i = 0; i < 4; i++) {
		pattern(a, count, i);
		check(pwrite(host, a, count, offset) == (ssize_t)count, "USB WRITE10");
		check(!fsync(host), "USB SYNCHRONIZE_CACHE");
		check(pread(file, b, count, offset) == (ssize_t)count && !memcmp(a, b, count), "backing receives USB write");
		pattern(a, count, i + 73);
		check(pwrite(file, a, count, offset) == (ssize_t)count && !fsync(file), "backing write");
		check(pread(host, b, count, offset) == (ssize_t)count && !memcmp(a, b, count), "USB READ10 exact bytes");
	}
	free(b);
	free(a);
	check(!close(host) && !close(file), "storage close");
	printf("META-IO storage cases=%u result=0\n", cases);
}

int main(int argc, char **argv)
{
	guard();
	check(argc == 4, "arguments");
	if (!strcmp(argv[1], "tty"))
		tty_test(argv[2], argv[3]);
	else {
		check(!strcmp(argv[1], "block"), "test mode");
		block_test(argv[2], argv[3]);
	}
	return 0;
}
