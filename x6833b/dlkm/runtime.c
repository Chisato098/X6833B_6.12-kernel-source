// SPDX-License-Identifier: GPL-2.0-only
/* User-side ABI and lifecycle checks, solely for the disposable virt initramfs. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "trans_sched_abi.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "runtime:%u: %s (errno=%d)\n", \
					 __LINE__, #c, errno); exit(1); } } while (0)
#define ERROR(expr, err) do { errno = 0; CHECK((expr) == -1 && errno == (err)); } while (0)
#define LOOK "/sys/module/look_around/parameters/"
#define SLAB "/sys/module/shrink_slabd/parameters/"
#define SCHED "/proc/trans_scheduler/"
#define CLOUD_ID "1003000015"

static int device(const char *name)
{
	int fd = open(name, O_RDWR | O_CLOEXEC);
	CHECK(fd >= 0);
	return fd;
}

static void get_text(const char *path, char *buf, size_t size)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	CHECK(fd >= 0);
	ssize_t len = read(fd, buf, size - 1);
	CHECK(len > 0 && (size_t)len < size - 1);
	buf[len] = 0;
	CHECK(close(fd) == 0);
}

static void expect(const char *path, const char *data)
{
	char buf[256];
	get_text(path, buf, sizeof(buf));
	if (strcmp(buf, data))
		fprintf(stderr, "%s: got '%s' expected '%s'\n", path, buf, data);
	CHECK(!strcmp(buf, data));
}

static void write_text(const char *path, const char *text, int err)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	CHECK(fd >= 0);
	if (err)
		ERROR(write(fd, text, strlen(text)), err);
	else
		CHECK(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
	CHECK(close(fd) == 0);
}

static void cloud(int fd, const char *id, const char *value)
{
	uint8_t data[192];
	uint32_t n = strlen(id), m = strlen(value), total = 12 + n + m;
	CHECK(total <= sizeof(data));
	memcpy(data, &total, 4);
	memcpy(data + 4, &n, 4);
	memcpy(data + 8, id, n);
	memcpy(data + 8 + n, &m, 4);
	memcpy(data + 12 + n, value, m);
	CHECK(ioctl(fd, _IOW('F', 1, uint64_t), data) == 0);
}

static void cloud_test(void)
{
	int fd = device("/dev/tranlog_cloudctl");
	expect(LOOK "enabled", "Y\n");
	cloud(fd, "1003000016", "kswapd_around+false;");
	expect(LOOK "enabled", "Y\n");
	cloud(fd, CLOUD_ID, "other+true;kswapd_around+false;");
	expect(LOOK "enabled", "N\n");
	cloud(fd, CLOUD_ID, "other+true;");
	expect(LOOK "enabled", "N\n");
	cloud(fd, CLOUD_ID, "kswapd_around+falseX;");
	expect(LOOK "enabled", "Y\n");
	cloud(fd, CLOUD_ID, "kswapd_around+false;");
	expect(LOOK "enabled", "N\n");
	CHECK(close(fd) == 0);
	puts("CLOUD:PASS");
}

static void slab_test(void)
{
	int fd = device("/dev/tranlog_cloudctl");

	expect(SLAB "enabled", "Y\n");
	cloud(fd, "1003000016", "kswapd_shrink+false;");
	expect(SLAB "enabled", "Y\n");
	cloud(fd, "1003000014", "kswapd_shrink+false;");
	expect(SLAB "enabled", "N\n");
	cloud(fd, "1003000014", "kswapd_around+true;");
	expect(SLAB "enabled", "N\n");
	expect(LOOK "enabled", "N\n");
	cloud(fd, "1003000014", "kswapd_shrink+true;");
	expect(SLAB "enabled", "Y\n");
	cloud(fd, "1003000014", "kswapd_shrink+0;");
	expect(SLAB "enabled", "N\n");
	CHECK(!close(fd));
}

/* Trigger the real kswapd on the 3 GiB lab machine. Raise its watermark
 * temporarily so a bounded allocation suffices, without approaching OOM.
 */
static void pressure(void)
{
	const char *ctl = "/proc/sys/vm/min_free_kbytes";
	const size_t limit = 1152UL << 20;
	char old[32], queued[32];
	unsigned char *pages;
	size_t i;

	CHECK(!access("/proc/device-tree/tran-sched-fixture", F_OK));
	CHECK(sysconf(_SC_PAGESIZE) == 4096 && sysconf(_SC_PHYS_PAGES) > 670000);
	pages = mmap(NULL, limit, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(pages != MAP_FAILED);
	get_text(ctl, old, sizeof(old));
	write_text(ctl, "1520000", 0);
	for (i = 0; i < limit; i += 4096) {
		__atomic_store_n(pages + i, (unsigned char)(i >> 12), __ATOMIC_RELAXED);
		if (!(i % (8 << 20))) {
			get_text(SLAB "queued", queued, sizeof(queued));
			if (strtoull(queued, NULL, 10))
				break;
		}
	}
	write_text(ctl, old, 0);
	CHECK(!munmap(pages, limit));
	printf("PRESSURE: %zu MiB\n", i >> 20);
}

/* Fault real, read-only pages on a loop-mounted filesystem in a guest memcg.
 * memory.reclaim may report EAGAIN after a partial reclaim of young mappings.
 */
static void reclaim(void)
{
	int fd = open("/vendor_dlkm/fixture", O_RDONLY);
	struct stat st;
	CHECK(fd >= 0 && fstat(fd, &st) == 0 && st.st_size == (32 << 20));
	size_t len = (size_t)st.st_size;
	const uint8_t *map = mmap(NULL, len, PROT_READ, MAP_PRIVATE, fd, 0);
	/* rmap deliberately excludes VM_RAND_READ and VM_SEQ_READ. */
	CHECK(map != MAP_FAILED);
	for (int round = 0; round < 3; round++) {
		for (size_t i = 0; i < len; i += 4096)
			CHECK(map[i] == (uint8_t)((i / 4096) % 251 + 1));
		int ctl = open("/tmp/cg/pages/memory.reclaim", O_WRONLY);
		CHECK(ctl >= 0);
		ssize_t n = write(ctl, "16777216", 8);
		CHECK(n == 8 || (n < 0 && errno == EAGAIN));
		CHECK(close(ctl) == 0);
	}
	CHECK(munmap((void *)map, len) == 0 && close(fd) == 0);
	puts("RECLAIM:PASS");
}

struct counters { unsigned records; uint64_t requests, expired; };

static struct counters counters(void)
{
	struct counters c;
	char buf[128];
	get_text(SCHED "stats", buf, sizeof(buf));
	CHECK(sscanf(buf, "records=%u requests=%" SCNu64 " expired=%" SCNu64,
		     &c.records, &c.requests, &c.expired) == 3);
	return c;
}

static uint64_t now(void)
{
	struct timespec t;
	CHECK(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) == 0);
	return (uint64_t)t.tv_sec * 1000000000ULL + t.tv_nsec;
}

static void burn(uint64_t ns)
{
	uint64_t start = now();
	do {
		for (unsigned i = 0; i < 32768; i++)
			__asm__ volatile("" ::: "memory");
	} while (now() - start < ns);
	CHECK(!sched_yield());
}

static uint32_t read_tag(int fd, pid_t tid)
{
	struct trans_ux ux = { .tid = tid, .tag = UINT32_MAX };
	CHECK(ioctl(fd, TRANS_READ_UX, &ux) == 0 && ux.tid == tid);
	return ux.tag;
}

static void tag(int fd, pid_t tid, uint32_t value)
{
	char label[64] = "qemu-ux";
	struct trans_ux ux = { .tid = tid, .tag = value, .label = (uintptr_t)label };
	CHECK(ioctl(fd, TRANS_WRITE_UX, &ux) == 0);
	CHECK(read_tag(fd, tid) == value);
}

static void report(int fd, pid_t tid, uint32_t wanted, int runtime)
{
	char buf[257];
	memset(buf, 0x7f, sizeof(buf));
	struct trans_report req = { .tid = tid, .buffer = (uintptr_t)buf, .length = 256 };
	CHECK(ioctl(fd, TRANS_REPORT, &req) == 0 && !buf[255] && buf[256] == 0x7f);
	uint64_t ns, sum;
	unsigned value, a, b;
	int id, group;
	CHECK(sscanf(buf, "comm=%*s pid=%d tgid=%d total_run=%" SCNu64
		     " sum_exec_runtime=%" SCNu64 " ux_tags=%x magic=%x,%x",
		     &id, &group, &ns, &sum, &value, &a, &b) == 7);
	CHECK(id == tid && group == getpid() && value == wanted);
	CHECK(a == 0x43484544 && b == 0x535f545f);
	if (runtime) {
		printf("ACCOUNT tid=%d ns=%" PRIu64 " sum=%" PRIu64 "\n", tid, ns, sum);
		CHECK(sum >= ns && ns >= trans_budget_ns(value, 0));
	}
}

static void permissions(int fd)
{
	int proc = open(SCHED "enable", O_WRONLY);
	CHECK(proc >= 0);
	pid_t child = fork();
	CHECK(child >= 0);
	if (!child) {
		unsigned value = 0;
		CHECK(!setgid(10000) && !setuid(10000));
		CHECK(ioctl(fd, TRANS_READ_ENABLE, &value) == 0 && value == 1);
		ERROR(ioctl(fd, TRANS_WRITE_ENABLE, &value), EPERM);
		ERROR(ioctl(fd, TRANS_DUMP, 0), EPERM);
		ERROR(write(proc, "1", 1), EPERM);
		_exit(0);
	}
	int status;
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
	CHECK(close(proc) == 0);
}

struct worker {
	int fd;
	int notify[2], gate[2];
};

static void *sleeper(void *arg)
{
	struct worker *w = arg;
	pid_t tid = syscall(SYS_gettid);
	CHECK(read_tag(w->fd, tid) == 0);
	CHECK(write(w->notify[1], &tid, sizeof(tid)) == sizeof(tid));
	char byte;
	for (int i = 0; i < 16; i++) {
		CHECK(read(w->gate[0], &byte, 1) == 1);
		CHECK(read_tag(w->fd, tid) == 8);
		CHECK(write(w->notify[1], "y", 1) == 1);
	}
	return NULL;
}

static void two_threads(int fd)
{
	struct worker w = { .fd = fd };
	CHECK(pipe(w.notify) == 0 && pipe(w.gate) == 0);
	pthread_t th;
	CHECK(!pthread_create(&th, NULL, sleeper, &w));
	pid_t other;
	CHECK(read(w.notify[0], &other, sizeof(other)) == sizeof(other));
	CHECK(other != getpid());
	tag(fd, other, 8);
	report(fd, other, 8, 0);
	CHECK(!read_tag(fd, getpid()) && counters().records == 1);
	for (int i = 0; i < 16; i++) {
		char byte;
		CHECK(write(w.gate[1], "x", 1) == 1);
		CHECK(read(w.notify[0], &byte, 1) == 1);
	}
	CHECK(!pthread_join(th, NULL));
	for (int i = 0; i < 500 && counters().records; i++)
		usleep(10000);
	CHECK(!counters().records && !read_tag(fd, other));
	for (int i = 0; i < 2; i++) {
		CHECK(!close(w.gate[i]));
		CHECK(!close(w.notify[i]));
	}
}

static void scheduler(void)
{
	int fd = device("/dev/trans_sched");
	unsigned val = 2;
	pid_t tid = syscall(SYS_gettid);
	cpu_set_t cpus;
	CPU_ZERO(&cpus);
	CPU_SET(2, &cpus);
	CHECK(!sched_setaffinity(0, sizeof(cpus), &cpus));
	expect(SCHED "enable", "enable=0\n");
	expect(SCHED "debug", "debug mode=0\n");
	ERROR(ioctl(fd, TRANS_WRITE_ENABLE, &val), EINVAL);
	CHECK(ioctl(fd, TRANS_READ_ENABLE, &val) == 0 && !val);
	write_text(SCHED "enable", "-1", EINVAL);
	write_text(SCHED "debug", "3", EINVAL);
	write_text(SCHED "enable", "1\n", 0);
	write_text(SCHED "debug", "2", 0);
	expect(SCHED "debug", "debug mode=2\n");
	write_text(SCHED "debug", "0", 0);
	CHECK(ioctl(fd, TRANS_READ_ENABLE, &val) == 0 && val == 1);
	permissions(fd);
	for (unsigned i = 0; i < 3; i++) {
		CHECK(ioctl(fd, TRANS_WRITE_SCENE, &i) == 0);
		CHECK(ioctl(fd, TRANS_READ_SCENE, &val) == 0 && val == i);
	}
	val = 3;
	ERROR(ioctl(fd, TRANS_WRITE_SCENE, &val), EINVAL);
	val = 0;
	CHECK(ioctl(fd, TRANS_WRITE_SCENE, &val) == 0);
	struct trans_ux invalid = { .tid = 32769, .tag = 1 };
	ERROR(ioctl(fd, TRANS_WRITE_UX, &invalid), EINVAL);
	invalid.tid = tid;
	invalid.tag = 3;
	ERROR(ioctl(fd, TRANS_WRITE_UX, &invalid), EINVAL);
	const uint32_t valid[] = { 1, 2, 4, 8, 256, 512, 1024, 2048, 1U << 24,
				   1U << 25, 1U << 26, 1U << 27 };
	for (unsigned i = 0; i < sizeof(valid) / sizeof(valid[0]); i++)
		tag(fd, tid, valid[i]);
	CHECK(counters().records == 1);
	tag(fd, tid, 0);
	CHECK(!counters().records);
	uint64_t expired = counters().expired;
	tag(fd, tid, 1024);
	burn(40000000);
	report(fd, tid, 1024, 1);
	CHECK(counters().expired > expired);
	tag(fd, tid, 0);
	two_threads(fd);
	CHECK(ioctl(fd, TRANS_DUMP, 0) == 0);
	struct counters c = counters();
	printf("SCHED:PASS records=%u requests=%" PRIu64 " expired=%" PRIu64 "\n",
	       c.records, c.requests, c.expired);
	val = 0;
	CHECK(ioctl(fd, TRANS_WRITE_ENABLE, &val) == 0);
	expect(SCHED "enable", "enable=0\n");
	CHECK(!close(fd));
}

int main(int argc, char **argv)
{
	char model[64];
	get_text("/proc/device-tree/model", model, sizeof(model));
	CHECK(!strcmp(model, "linux,dummy-virt") && argc == 2);
	if (!strcmp(argv[1], "cloud"))
		cloud_test();
	else if (!strcmp(argv[1], "enable")) {
		int fd = device("/dev/tranlog_cloudctl");
		cloud(fd, CLOUD_ID, "kswapd_around+true;");
		expect(LOOK "enabled", "Y\n");
		CHECK(!close(fd));
	} else if (!strcmp(argv[1], "reclaim"))
		reclaim();
	else if (!strcmp(argv[1], "slab"))
		slab_test();
	else if (!strcmp(argv[1], "pressure"))
		pressure();
	else if (!strcmp(argv[1], "sched"))
		scheduler();
	else
		return 2;
	return 0;
}
