// SPDX-License-Identifier: GPL-2.0-only
/* Real proc/write/mmap/fork/teardown calls, only inside the marked RAM guest. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "fs3001_stream.h"

#define PARAMS "/sys/module/fs3001_lifecycle_test/parameters/"
static __thread unsigned int cases __attribute__((aligned(64)));

static void check(int result, const char *name)
{
	cases++;
	if (!result) {
		fprintf(stderr, "FS3001-STREAM FAIL %s errno=%d\n", name, errno);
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

static void setting(const char *path, const char *value)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);

	check(fd >= 0, path);
	check(write(fd, value, strlen(value)) == (ssize_t)strlen(value), "fixture setting");
	check(!close(fd), "close setting");
}

static uint64_t milliseconds(void)
{
	struct timespec time;

	check(!clock_gettime(CLOCK_MONOTONIC, &time), "monotonic time");
	return time.tv_sec * 1000ULL + time.tv_nsec / 1000000;
}

static int state(unsigned long long *bytes, unsigned int *active)
{
	char buffer[128];
	int result;

	text("/proc/tiktap_buf", buffer, sizeof(buffer));
	check(sscanf(buffer, "result=%d bytes=%llu active=%u", &result, bytes, active) == 3, "stream state");
	return result;
}

static int wait_idle(unsigned long long *bytes)
{
	unsigned int active;
	uint64_t deadline = milliseconds() + 4000;
	int result;

	do {
		result = state(bytes, &active);
		if (!active && result != -EINPROGRESS)
			return result;
		check(milliseconds() < deadline, "bounded stream completion");
		usleep(1000);
	} while (1);
}

static void begin(int fd)
{
	check(write(fd, "x", 1) == 1, "one-byte start doorbell");
}

static void prepare_slot(struct fs3001_stream_slot *slot, int length, unsigned int *position)
{
	/* These are address-test bytes, not firmware, audio or motor waveforms. */
	for (int i = 0; i < FS3001_STREAM_PAYLOAD; i++)
		slot->data[i] = (((*position) + i) * 29U + 7) & 255;
	if (length > 0)
		*position += length;
	slot->length = length;
	slot->kernel_next = UINT64_MAX;
	slot->user_next = 0x0123456789abcdefULL;
	slot->reg_addr = 0x30;
}

static void publish(struct fs3001_stream_slot *slot, int length, unsigned int *position)
{
	prepare_slot(slot, length, position);
	__atomic_store_n(&slot->status, FS3001_STREAM_VALID, __ATOMIC_RELEASE);
}

static void competing_interfaces(void)
{
	static const char * const names[] = {
		"state", "duration", "activate", "activate_mode", "index", "gain", "seq", "loop",
		"register", "registers", "rtp", "ram_update", "f0", "f0_ref", "cali", "cali_mode",
		"f0_save", "osc_save", "cont", "cont_drv_lvl", "cont_drv_time", "brk_times",
		"vbat_monitor", "lra_resistance", "sram_size", "vbat_mode", "osc_cali", "gun_type",
		"bullet_nr", "haptic_audio", "bypass_system_gain", "version", "reg_inits", "reset",
		"debug_enable", "effect_id", "buf_size", "Qos_time", "auto_brake",
	};
	char path[192], buffer[16];
	int fd;

	setting(PARAMS "competition", "1");
	text(PARAMS "competition", buffer, sizeof(buffer));
	check(buffer[0] == 'Y', "LED/FF/IRQ producers excluded");
	for (unsigned int i = 0; i < sizeof(names) / sizeof(*names); i++) {
		snprintf(path, sizeof(path), "/sys/class/leds/foursemi_vibrator/vibrator/%s", names[i]);
		fd = open(path, O_RDONLY | O_CLOEXEC);
		check(fd >= 0, "open hardware sysfs read while streaming");
		check(read(fd, buffer, sizeof(buffer)) < 0 && errno == EBUSY, "sysfs read excluded from stream");
		check(!close(fd), "close excluded sysfs read");
		fd = open(path, O_WRONLY | O_CLOEXEC);
		check(fd >= 0, "open hardware sysfs write while streaming");
		check(write(fd, "0", 1) < 0 && errno == EBUSY, "sysfs write excluded from stream");
		check(!close(fd), "close excluded sysfs write");
	}
}

static unsigned int scalar(const char *name)
{
	char path[192], buffer[48];

	snprintf(path, sizeof(path), PARAMS "%s", name);
	text(path, buffer, sizeof(buffer));
	return strtoul(buffer, NULL, 10);
}

static void snapshot_race(int fd, struct fs3001_stream_slot *ring)
{
	unsigned long long bytes;
	unsigned int position = 0, before = scalar("starts");
	uint64_t deadline;

	setting(PARAMS "stream_fault", "4");
	begin(fd);
	publish(&ring[0], 32, &position);
	deadline = milliseconds() + 2000;
	while (scalar("starts") == before) {
		check(milliseconds() < deadline, "hardware starts only after private snapshot");
		usleep(100);
	}
	/* The worker is waiting on the FIFO after its length/payload snapshot. */
	ring[0].length = -32768;
	ring[0].reg_addr = 0xff;
	ring[0].kernel_next = UINT64_MAX;
	ring[0].user_next = UINT64_MAX;
	memset(ring[0].data, 0xa5, sizeof(ring[0].data));
	setting(PARAMS "stream_fault", "0");
	check(!wait_idle(&bytes) && bytes == 32, "shared mutation cannot change snapshot transfer");
	check(scalar("captured") == 32 && !scalar("mismatches"), "snapshot preserves every original byte");
	for (int i = 0; i < FS3001_STREAM_PAYLOAD; i++)
		check((unsigned char)ring[0].data[i] == (i < 32 ? 0 : 0xa5), "clearing uses private bounded length");
}

static void continuous_ring(int fd, struct fs3001_stream_slot *ring)
{
	unsigned long long bytes;
	unsigned int position = 0;
	uint64_t deadline;

	setting(PARAMS "stream_fault", "9");
	begin(fd);
	for (int i = 0; i < FS3001_STREAM_SLOTS; i++)
		prepare_slot(&ring[i], FS3001_STREAM_PAYLOAD, &position);
	for (int i = FS3001_STREAM_SLOTS - 1; i >= 0; i--)
		__atomic_store_n(&ring[i].status, FS3001_STREAM_VALID, __ATOMIC_RELEASE);
	deadline = milliseconds() + 8000;
	for (int frame = FS3001_STREAM_SLOTS; frame < FS3001_STREAM_SLOTS * 4; frame++) {
		struct fs3001_stream_slot *slot = &ring[frame % FS3001_STREAM_SLOTS];

		while (__atomic_load_n(&slot->status, __ATOMIC_ACQUIRE) != FS3001_STREAM_FINISHED) {
			check(milliseconds() < deadline, "bounded ring refill");
			usleep(100);
		}
		publish(slot, FS3001_STREAM_PAYLOAD, &position);
	}
	check(!wait_idle(&bytes) && bytes == position && bytes == 64000, "four complete ring wraps without truncation");
	check(scalar("captured") == position && !scalar("mismatches"), "all continuous-ring I2C bytes match");
	setting(PARAMS "stream_fault", "0");
}

static void token(int fd)
{
	struct pollfd wait = { .fd = fd, .events = POLLIN };
	char value;

	check(poll(&wait, 1, 5000) == 1 && read(fd, &value, 1) == 1, "bounded child handshake");
}

static void mapping_lifetime(int fd, struct fs3001_stream_slot *ring)
{
	int to_child[2], to_parent[2], status;
	pid_t child;

	check(!pipe(to_child) && !pipe(to_parent), "fork pipes");
	child = fork();
	check(child >= 0, "fork mapped ring");
	if (!child) {
		close(to_child[1]);
		close(to_parent[0]);
		token(to_child[0]);
		check(((unsigned char *)ring)[FS3001_STREAM_BYTES - 1] == 0x39, "child mapping after device removal");
		ring[0].bit = 0x7e;
		check(write(to_parent[1], "r", 1) == 1, "child shared mapping");
		token(to_child[0]);
		check(!munmap(ring, FS3001_STREAM_BYTES), "child unmap");
		check(!close(fd), "child close removed proc fd");
		_exit(0);
	}
	close(to_child[0]);
	close(to_parent[1]);
	setting(PARAMS "detach", "1");
	check(access("/proc/tiktap_buf", F_OK) < 0 && errno == ENOENT, "proc removed");
	check(write(fd, "x", 1) < 0 && errno == EIO, "old proc fd refuses I/O");
	check(mmap(NULL, FS3001_STREAM_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED,
	      "old proc fd refuses new mapping");
	((unsigned char *)ring)[FS3001_STREAM_BYTES - 1] = 0x39;
	check(write(to_child[1], "g", 1) == 1, "release child after remove");
	token(to_parent[0]);
	check(ring[0].bit == 0x7e, "detached mapping remains shared");
	check(!munmap(ring, FS3001_STREAM_BYTES), "parent unmap");
	check(!close(fd), "parent close removed proc fd");
	errno = 0;
	check(syscall(SYS_delete_module, "fs3001_lifecycle_test", O_NONBLOCK) < 0 &&
	      (errno == EWOULDBLOCK || errno == EBUSY), "child VMA pins module");
	check(write(to_child[1], "q", 1) == 1, "child finish");
	check(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status), "child VMA released");
	check(!close(to_child[1]) && !close(to_parent[0]), "close pipes");
}

int main(void)
{
	static const int invalid[] = { -32768, -1, 0, 1001, 32767 };
	static const int lengths[FS3001_STREAM_SLOTS] = {
		1, 15, 16, 17, 63, 127, 255, 256, 257, 511, 512, 767, 999, 1000, 12, 61,
	};
	struct fs3001_stream_slot *ring;
	unsigned char *alias;
	unsigned long long bytes;
	unsigned int position, active;
	char buffer[128], value[16];
	int fd, result;

	_Static_assert(sizeof(*ring) == 1024, "stock slot stride");
	text("/proc/device-tree/model", buffer, sizeof(buffer));
	check(!strcmp(buffer, "linux,dummy-virt"), "QEMU-only model");
	check(!access("/proc/device-tree/fs3001-lifecycle-fixture", F_OK), "marked RAM fixture");
	check(!access(PARAMS "transport", F_OK), "inert supplier fixture exists");
	fd = open("/proc/tiktap_buf", O_RDWR | O_CLOEXEC);
	check(fd >= 0, "open stock stream interface");
	check(mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED, "short map refused");
	check(mmap(NULL, FS3001_STREAM_BYTES, PROT_READ, MAP_SHARED, fd, 0) == MAP_FAILED, "read-only map refused");
	check(mmap(NULL, FS3001_STREAM_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0) == MAP_FAILED, "private map refused");
	check(mmap(NULL, FS3001_STREAM_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 4096) == MAP_FAILED, "offset map refused");
	check(mmap(NULL, FS3001_STREAM_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_SHARED, fd, 0) == MAP_FAILED, "executable map refused");
	ring = mmap(NULL, FS3001_STREAM_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	check(ring != MAP_FAILED, "map exact stock ring");
	check(mprotect(ring, FS3001_STREAM_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC) < 0, "mprotect cannot add execute");
	check(mremap(ring, FS3001_STREAM_BYTES, FS3001_STREAM_BYTES * 2, MREMAP_MAYMOVE) == MAP_FAILED,
	      "ring mapping cannot expand");
	alias = mmap(NULL, FS3001_STREAM_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	check(alias != MAP_FAILED, "second shared ring mapping");
	check(!munmap(alias + 4096, 4096), "split VMA by partial unmap");
	alias[FS3001_STREAM_BYTES - 1] = 0x17;
	check(((unsigned char *)ring)[FS3001_STREAM_BYTES - 1] == 0x17, "split VMA still shares ring pages");
	check(!munmap(alias, 4096) && !munmap(alias + 8192, 8192), "both split VMA references released");
	for (int i = 0; i < FS3001_STREAM_SLOTS; i++) {
		check(!ring[i].kernel_next && !ring[i].user_next, "no shared kernel pointers");
		check(ring[i].bit == i && ring[i].reg_addr == 0x30, "stock slot layout");
	}
	check(write(fd, "bad", 3) < 0 && errno == EINVAL, "unknown doorbell length refused");
	check(syscall(SYS_write, fd, (void *)1, 1) < 0 && errno == EFAULT, "unreadable doorbell refused");
	check(ioctl(fd, 0x12345678, 0) < 0 && errno == ENOTTY, "no false-success ioctl");
	for (unsigned int i = 0; i < sizeof(invalid) / sizeof(*invalid); i++) {
		begin(fd);
		position = 0;
		publish(&ring[0], invalid[i], &position);
		check(wait_idle(&bytes) == -EINVAL && !bytes, "invalid length never transferred");
	}
	begin(fd);
	position = 0;
	ring[0].length = 16;
	ring[0].reg_addr = 0xff;
	__atomic_store_n(&ring[0].status, FS3001_STREAM_VALID, __ATOMIC_RELEASE);
	check(wait_idle(&bytes) == -EINVAL && !bytes, "untrusted register address refused");
	begin(fd);
	__atomic_store_n(&ring[0].status, 0x19, __ATOMIC_RELEASE);
	check(wait_idle(&bytes) == -EINVAL && !bytes, "unknown first status refused");
	for (int pass = 0; pass < 3; pass++) {
		begin(fd);
		position = 0;
		for (int i = 0; i < FS3001_STREAM_SLOTS; i++) {
			prepare_slot(&ring[i], lengths[i], &position);
		}
		for (int i = FS3001_STREAM_SLOTS - 1; i >= 0; i--)
			__atomic_store_n(&ring[i].status, FS3001_STREAM_VALID, __ATOMIC_RELEASE);
		result = wait_idle(&bytes);
		if (result || bytes != position)
			fprintf(stderr, "FS3001-STREAM payload result=%d bytes=%llu expected=%u first=%u last=%u\n",
				result, bytes, position, ring[0].status, ring[15].status);
		check(!result && bytes == position, "exact ring payload length");
		for (int i = 0; i < FS3001_STREAM_SLOTS; i++)
			check(ring[i].status == FS3001_STREAM_FINISHED && !ring[i].length, "slot finished only after actual I2C");
		for (int i = 0; i < FS3001_STREAM_SLOTS; i++)
			for (int n = 0; n < lengths[i]; n++)
				check(!ring[i].data[n], "only validated consumed payload cleared");
		text(PARAMS "captured", buffer, sizeof(buffer));
		check(strtoul(buffer, NULL, 10) == position, "actual I2C byte count");
		text(PARAMS "mismatches", buffer, sizeof(buffer));
		check(strtoul(buffer, NULL, 10) == 0, "every I2C payload byte matches");
	}
	for (int fault = 1; fault <= 7; fault++) {
		snprintf(value, sizeof(value), "%d", fault);
		setting(PARAMS "stream_fault", value);
		begin(fd);
		position = 0;
		publish(&ring[0], 32, &position);
		result = wait_idle(&bytes);
		check(result == (fault == 1 ? -EIO : fault == 4 ? -ETIMEDOUT : -EREMOTEIO), "real I2C/fifo/programming fault propagated");
		check(!bytes && ring[0].status != FS3001_STREAM_FINISHED, "failed frame is not acknowledged");
		setting(PARAMS "stream_fault", "0");
	}
	snapshot_race(fd, ring);
	continuous_ring(fd, ring);
	/* Cleanup failure must be visible even after successful payload delivery. */
	begin(fd);
	setting(PARAMS "stream_fault", "8");
	position = 0;
	publish(&ring[0], 32, &position);
	check(wait_idle(&bytes) == -EREMOTEIO && bytes == 32, "cleanup error is not false success");
	setting(PARAMS "stream_fault", "0");
	check(write(fd, "x", 1) < 0 && errno == EAGAIN, "unsafe RAM state cannot restart");
	setting(PARAMS "reload", "1");
	setting(PARAMS "stream_fault", "10");
	check(write(fd, "x", 1) < 0 && errno == EREMOTEIO, "prepare error returned synchronously");
	check(state(&bytes, &active) == -EREMOTEIO && !active && !bytes, "failed prepare leaves no worker or stale byte count");
	setting(PARAMS "stream_fault", "0");
	setting(PARAMS "reload", "1");
	begin(fd);
	check(wait_idle(&bytes) == -ETIMEDOUT && !bytes, "empty first buffer timeout");
	setting(PARAMS "stream_fault", "4");
	begin(fd);
	position = 0;
	publish(&ring[0], 32, &position);
	check(state(&bytes, &active) == -EINPROGRESS && active, "active stalled transfer");
	competing_interfaces();
	check(write(fd, "q\n", 2) == 2, "two-byte stop cancels transfer");
	check(!wait_idle(&bytes) && !bytes, "cancel drains worker");
	setting(PARAMS "stream_fault", "0");
	/* Detach with an active first-buffer wait AND live parent/child VMAs. */
	begin(fd);
	mapping_lifetime(fd, ring);
	printf("FS3001-STREAM io-cases=%u result=0\n", cases);
	return 0;
}
