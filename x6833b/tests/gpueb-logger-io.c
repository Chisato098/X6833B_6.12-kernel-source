// SPDX-License-Identifier: GPL-2.0-only
/* Real GPUEB logger read/poll/sysfs/devres calls in the marked RAM guest only. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PARAMS "/sys/module/gpueb_logger_test/parameters/"
#define ENABLE "/sys/class/misc/gpueb/gpueb_mobile_log"
#define CAPACITY 1048576U
static __thread unsigned int cases __attribute__((aligned(64)));

static void check(int result, const char *name)
{
	cases++;
	if (!result) {
		fprintf(stderr, "GPUEB-LOGGER FAIL %s errno=%d\n", name, errno);
		exit(1);
	}
}

static void text(const char *path, char *buffer, size_t size)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t count;

	check(fd >= 0, path);
	count = read(fd, buffer, size - 1);
	check(count > 0, "read text");
	buffer[count] = 0;
	check(!close(fd), "close text");
}

static void write_text(const char *path, const char *data)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	size_t length = strlen(data);

	check(fd >= 0, path);
	check(write(fd, data, length) == (ssize_t)length, "write setting");
	check(!close(fd), "close setting");
}

static void setting(const char *key, int value)
{
	char path[192], data[32];

	snprintf(path, sizeof(path), PARAMS "%s", key);
	snprintf(data, sizeof(data), "%d", value);
	write_text(path, data);
}

static long scalar(const char *key)
{
	char path[192], data[48];

	snprintf(path, sizeof(path), PARAMS "%s", key);
	text(path, data, sizeof(data));
	return strtol(data, NULL, 10);
}

static void cursors(unsigned int read, unsigned int write)
{
	char data[64];

	snprintf(data, sizeof(data), "%u %u", read, write);
	write_text(PARAMS "cursors", data);
}

static uint64_t milliseconds(void)
{
	struct timespec time;

	check(!clock_gettime(CLOCK_MONOTONIC, &time), "monotonic clock");
	return time.tv_sec * 1000ULL + time.tv_nsec / 1000000;
}

static int open_logger(void)
{
	char buffer[64];
	unsigned int major_id, minor_id;
	int fd;

	text("/sys/class/misc/gpueb/dev", buffer, sizeof(buffer));
	check(sscanf(buffer, "%u:%u", &major_id, &minor_id) == 2, "logger dev_t");
	if (unlink("/dev/gpueb") && errno != ENOENT)
		check(0, "unlink old node");
	check(!mknod("/dev/gpueb", S_IFCHR | 0600, makedev(major_id, minor_id)), "logger node");
	fd = open("/dev/gpueb", O_RDONLY | O_CLOEXEC);
	check(fd >= 0, "open real logger");
	return fd;
}

static void payload(const unsigned char *data, size_t length, unsigned int position)
{
	for (size_t i = 0; i < length; i++)
		check(data[i] == (((position + i) * 19U + 11) & 255), "exact ring bytes");
}

static short readiness(int fd, int timeout)
{
	struct pollfd request = { .fd = fd, .events = POLLIN };
	int result = poll(&request, 1, timeout);

	check(result >= 0, "logger poll");
	return request.revents;
}

static void failed_enable(const char *data, int expected)
{
	int fd = open(ENABLE, O_WRONLY | O_CLOEXEC);

	check(fd >= 0, "open enable sysfs");
	check(write(fd, data, strlen(data)) < 0 && errno == expected, "enable reports failure");
	check(!close(fd), "close failed enable");
}

static void child_success(pid_t pid)
{
	int status;

	check(waitpid(pid, &status, 0) == pid, "wait child");
	check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "child succeeded");
}

static void wait_detached(void)
{
	char buffer[16];
	uint64_t deadline = milliseconds() + 1000;

	do {
		text(PARAMS "detached", buffer, sizeof(buffer));
		if (buffer[0] == 'Y')
			return;
		check(milliseconds() < deadline, "bounded devres removal");
		usleep(1000);
	} while (1);
}

int main(void)
{
	static const unsigned int lengths[] = { 0, 1, 2, 7, 31, 511, 512, 513, 4096, 8192 };
	static const unsigned int positions[] = { 0, 1, 17, 511, CAPACITY / 2, CAPACITY - 3, CAPACITY - 1 };
	unsigned char data[8192], *mapping;
	char buffer[128];
	unsigned int end, expected;
	uint64_t deadline;
	pid_t child, remover;
	long calls;
	int fd, fresh;

	text("/proc/device-tree/model", buffer, sizeof(buffer));
	check(!strcmp(buffer, "linux,dummy-virt"), "dummy guest guard");
	check(!access("/proc/device-tree/gpueb-logger-fixture", F_OK), "logger fixture marker");
	fd = open_logger();
	check(lseek(fd, 0, SEEK_SET) < 0 && errno == ESPIPE, "nonseekable logger");
	for (unsigned int i = 0; i < sizeof(positions) / sizeof(*positions); i++) {
		for (unsigned int j = 0; j < sizeof(lengths) / sizeof(*lengths); j++) {
			end = (positions[i] + 7001) % CAPACITY;
			cursors(positions[i], end);
			expected = CAPACITY - positions[i];
			if (expected > 7001)
				expected = 7001;
			if (expected > lengths[j])
				expected = lengths[j];
			check(read(fd, data, lengths[j]) == expected, "bounded contiguous ring read");
			payload(data, expected, positions[i]);
			check(scalar("read_position") == (positions[i] + expected) % CAPACITY,
			      "only returned bytes consume ring");
		}
	}
	cursors(CAPACITY - 3, 8);
	check(read(fd, data, sizeof(data)) == 3, "wrapped tail");
	payload(data, 3, CAPACITY - 3);
	check(read(fd, data, sizeof(data)) == 8, "wrapped prefix");
	payload(data, 8, 0);
	check(!read(fd, data, sizeof(data)), "empty is EOF not constant placeholder bytes");
	check(!readiness(fd, 0), "empty poll");

	for (unsigned int i = 1; i <= 5; i++) {
		setting("geometry", i);
		check(read(fd, data, 1) < 0 && errno == EIO, "untrusted geometry rejected");
		check(readiness(fd, 0) & POLLERR, "bad geometry poll error");
		setting("geometry", 0);
	}
	for (unsigned int i = 0; i < 4; i++) {
		cursors(i & 1 ? 0 : UINT32_MAX, i & 1 ? UINT32_MAX : 0);
		if (i >= 2)
			cursors(i & 1 ? 0 : CAPACITY, i & 1 ? CAPACITY : 0);
		check(read(fd, data, 1) < 0 && errno == EIO, "invalid ring cursors rejected");
		check(readiness(fd, 0) & POLLERR, "invalid cursor poll error");
	}
	cursors(0, 1024);
	check(read(fd, (void *)(uintptr_t)1, 1024) < 0 && errno == EFAULT, "real total copy fault");
	check(!scalar("read_position"), "copy fault retains cursor");
	mapping = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	check(mapping != MAP_FAILED, "partial copy mapping");
	check(!mprotect(mapping + 4096, 4096, PROT_NONE), "partial copy inaccessible page");
	check(read(fd, mapping + 3584, 1024) == 512, "actual partial user copy returns512");
	payload(mapping + 3584, 512, 0);
	check(scalar("read_position") == 512, "partial copy consumes exactly512");
	check(read(fd, data, 1024) == 512, "uncopied suffix remains available");
	payload(data, 512, 512);
	check(!munmap(mapping, 8192), "unmap copy fixture");

	cursors(0, 0);
	child = fork();
	check(child >= 0, "fork RAM producer");
	if (!child) {
		usleep(50000);
		cursors(0, 128);
		_exit(0);
	}
	check(readiness(fd, 1000) & POLLIN, "poll wakes for real asynchronous cursor update");
	child_success(child);
	check(read(fd, data, sizeof(data)) == 128, "consume asynchronously published log");
	payload(data, 128, 0);
	usleep(50000);
	check(!scalar("poll_pending"), "no periodic wakeups without a poll waiter");

	write_text(ENABLE, "1");
	text(ENABLE, buffer, sizeof(buffer));
	check(strstr(buffer, "is enabled") != NULL && scalar("last_enable") == 1, "enable IPI and state");
	write_text(ENABLE, "0");
	text(ENABLE, buffer, sizeof(buffer));
	check(strstr(buffer, "is disabled") != NULL && scalar("last_enable") == 0, "disable is not forced to enable");
	calls = scalar("ipi_calls");
	failed_enable("2", EINVAL);
	failed_enable("-1", EINVAL);
	failed_enable("bad", EINVAL);
	check(scalar("ipi_calls") == calls, "invalid enable does not reach IPI");
	setting("ipi_channel", -1);
	failed_enable("1", ENODEV);
	check(scalar("ipi_calls") == calls, "missing channel does not send");
	setting("ipi_channel", 3);
	for (int error = -10; error <= 1; error++) {
		if (!error)
			continue;
		setting("ipi_result", error);
		failed_enable("1", error == -6 || error == -7 ? ETIMEDOUT : EIO);
		text(ENABLE, buffer, sizeof(buffer));
		check(strstr(buffer, "is disabled") != NULL, "failed IPI cannot publish enable success");
	}
	setting("ipi_result", 0);

	cursors(0, 0);
	child = fork();
	check(child >= 0, "fork device removal");
	if (!child) {
		usleep(50000);
		setting("attached", 0);
		_exit(0);
	}
	check(readiness(fd, 1000) & (POLLHUP | POLLERR), "removal wakes poll waiter");
	child_success(child);
	wait_detached();
	check(read(fd, data, 1) < 0 && errno == ENODEV, "old file refuses read after removal");
	check(access(ENABLE, F_OK) < 0 && errno == ENOENT, "sysfs withdrawn by actual devres action");
	setting("attached", 1);
	fresh = open_logger();
	cursors(0, 1);
	check(read(fd, data, 1) < 0 && errno == ENODEV, "old descriptor cannot consume new generation");
	check(readiness(fd, 0) & POLLHUP, "old descriptor remains hung up after rebind");
	check(read(fresh, data, 1) == 1, "fresh descriptor sees new generation");
	payload(data, 1, 0);
	check(!close(fd), "close old generation");
	fd = fresh;

	setting("block_ipi", 1);
	child = fork();
	check(child >= 0, "fork sleeping IPI writer");
	if (!child) {
		write_text(ENABLE, "1");
		_exit(0);
	}
	deadline = milliseconds() + 1000;
	do {
		text(PARAMS "ipi_entered", buffer, sizeof(buffer));
		if (buffer[0] == 'Y')
			break;
		check(milliseconds() < deadline, "IPI callback entered");
		usleep(1000);
	} while (1);
	remover = fork();
	check(remover >= 0, "fork removal behind IPI");
	if (!remover) {
		setting("attached", 0);
		_exit(0);
	}
	usleep(50000);
	text(PARAMS "detached", buffer, sizeof(buffer));
	check(buffer[0] == 'N', "mapping retained while IPI callback sleeps");
	setting("release_ipi", 1);
	child_success(child);
	child_success(remover);
	wait_detached();
	check(read(fd, data, 1) < 0 && errno == ENODEV, "in-flight IPI drained before retirement");
	check(!close(fd), "close logger");
	check(!scalar("failures"), "actual callback assertions");
	check(!unlink("/dev/gpueb"), "remove guest node");
	printf("GPUEB-LOGGER io-cases=%u result=0\n", cases);
	return 0;
}
