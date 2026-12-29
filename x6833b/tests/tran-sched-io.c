// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include "tran_sched.h"

struct tran_sched_query {
	int scene, uid, cold, animation, animation_task, cpu, hook_cpu;
	struct tran_sched_key keys[TRAN_SCHED_KEYS];
};

#define TRAN_SCHED_QUERY _IOR('s', 1, struct tran_sched_query)
#define CHECK(x) do { cases++; if (!(x)) { \
	fprintf(stderr, "TRAN-SCHED FAIL line=%d expr=%s errno=%d\n", __LINE__, #x, errno); \
	exit(1); } } while (0)
static unsigned int cases;
static int probe;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static int ready, command, finished, worker_policy, worker_cpu, worker_errno;
static cpu_set_t worker_affinity;

static ssize_t control(const char *name, const void *data, size_t len)
{
	char path[128];
	int fd, saved;
	ssize_t ret;

	snprintf(path, sizeof(path), "/proc/tran_sched/%s", name);
	fd = open(path, O_WRONLY);
	if (fd < 0)
		return -1;
	ret = write(fd, data, len);
	saved = errno;
	close(fd);
	errno = saved;
	return ret;
}

static void put(const char *name, const char *data)
{
	CHECK(control(name, data, strlen(data)) == (ssize_t)strlen(data));
}

static struct tran_sched_query state(void)
{
	struct tran_sched_query q;

	CHECK(!ioctl(probe, TRAN_SCHED_QUERY, &q));
	return q;
}

static void *render(void *unused)
{
	struct tran_sched_query q;
	int next;

	(void)unused;
	prctl(PR_SET_NAME, "RenderThread");
	pthread_mutex_lock(&lock);
	ready = 1;
	pthread_cond_broadcast(&wake);
	for (;;) {
		while (command == finished)
			pthread_cond_wait(&wake, &lock);
		next = command;
		if (next < 0)
			break;
		/* Discovery must come from the genuine wakeup hook, not a test call. */
		worker_errno = ioctl(probe, TRAN_SCHED_QUERY, &q);
		if (!worker_errno && !q.animation_task)
			worker_errno = -123;
		worker_policy = sched_getscheduler(0);
		worker_cpu = sched_getcpu();
		sched_getaffinity(0, sizeof(worker_affinity), &worker_affinity);
		finished = next;
		pthread_cond_broadcast(&wake);
	}
	pthread_mutex_unlock(&lock);
	return NULL;
}

static void inspect_worker(void)
{
	pthread_mutex_lock(&lock);
	command++;
	pthread_cond_broadcast(&wake);
	while (finished != command)
		pthread_cond_wait(&wake, &lock);
	CHECK(!worker_errno);
	pthread_mutex_unlock(&lock);
}

int main(void)
{
	struct tran_sched_query q;
	struct sched_param original_param;
	cpu_set_t original, mask;
	pthread_t thread;
	char uid[32], sys[64], value[128];
	FILE *file;
	unsigned int major, minor;
	int original_policy, fd, status;
	pid_t child;

	file = fopen("/proc/device-tree/model", "r");
	CHECK(file && fgets(value, sizeof(value), file));
	fclose(file);
	CHECK(!strcmp(value, "linux,dummy-virt"));
	CHECK(!access("/proc/device-tree/tran-sched-fixture", F_OK));
	file = fopen("/sys/class/misc/tran_sched_probe/dev", "r");
	CHECK(file && fscanf(file, "%u:%u", &major, &minor) == 2);
	fclose(file);
	CHECK(!mknod("/dev/tran_sched_probe", S_IFCHR | 0600, makedev(major, minor)) || errno == EEXIST);
	probe = open("/dev/tran_sched_probe", O_RDWR);
	CHECK(probe >= 0);
	CHECK(!sched_getaffinity(0, sizeof(original), &original));
	CHECK(CPU_ISSET(7, &original));
	original_policy = sched_getscheduler(0);
	CHECK(!sched_getparam(0, &original_param));
	q = state(); CHECK(!q.scene && !q.cold && !q.animation);
	CHECK(q.cpu == -1 && q.hook_cpu == 1234);
	put("key_tasks", "key0 key1 key2 key3\n");
	snprintf(uid, sizeof(uid), "%u", getuid()); put("uid", uid);
	put("scene", "1");
	for (int i = 0; i < 4; i++) {
		char comm[16]; snprintf(comm, sizeof(comm), "key%d", i);
		put("key_tasks", "key0 key1 key2 key3\n");
		CHECK(!prctl(PR_SET_NAME, comm));
		q = state(); CHECK(q.cold && q.cpu == 7 - i && q.hook_cpu == 7 - i);
		CHECK(q.keys[i].pid == getpid());
	}
	CPU_ZERO(&mask); CPU_SET(0, &mask);
	CHECK(!sched_setaffinity(0, sizeof(mask), &mask));
	q = state(); CHECK(q.cold && q.cpu == -1 && q.hook_cpu == -1);
	CHECK(!sched_setaffinity(0, sizeof(original), &original));
	/* Name-cache identity persists after rename, but does not affect CPU naming. */
	CHECK(!prctl(PR_SET_NAME, "other"));
	q = state(); CHECK(q.cold && q.cpu == -1);
	put("uid", "10000"); q = state(); CHECK(!q.cold && !q.keys[0].pid);
	put("uid", uid);
	put("key_tasks", "newname"); q = state(); CHECK(!q.cold);
	CHECK(control("scene", "2147483648", 10) == -1 && errno == ERANGE);
	CHECK(control("scene", "1\0bad", 5) == -1 && errno == EINVAL);
	CHECK(control("scene", "1 2", 3) == -1 && errno == EINVAL);
	CHECK(control("uid", "-1", 2) == -1 && errno == ERANGE);
	CHECK(control("key_tasks", "a b c d e", 9) == -1 && errno == E2BIG);
	CHECK(control("key_tasks", "a a", 3) == -1 && errno == EINVAL);
	CHECK(control("key_tasks", "abcdefghijklmnop", 16) == -1 && errno == ENAMETOOLONG);
	fd = open("/proc/tran_sched/scene", O_WRONLY); CHECK(fd >= 0);
	errno = 0;
	CHECK(syscall(SYS_write, fd, (void *)1, 1) == -1 && errno == EFAULT); close(fd);
	q = state(); CHECK(q.scene == 1 && !strcmp(q.keys[0].comm, "newname"));
	for (int i = -1; i <= 8; i++) {
		snprintf(sys, sizeof(sys), "%d", i); put("scene", sys);
		q = state(); CHECK(q.animation == (i >= 2 && i <= 6));
	}
	put("scene", "0"); q = state(); CHECK(!q.uid && !q.keys[0].comm[0]);
	child = fork(); CHECK(child >= 0);
	if (!child) {
		if (setgid(65534) || setuid(65534)) _exit(2);
		errno = 0;
		_exit(control("scene", "2", 1) == -1 && errno == EPERM ? 0 : 3);
	}
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
	/* Real userspace launcher/render tasks; verify actual scheduling and restore. */
	CHECK(!prctl(PR_SET_NAME, "ion.XOSLauncher"));
	CHECK(!pthread_create(&thread, NULL, render, NULL));
	pthread_mutex_lock(&lock);
	while (!ready) pthread_cond_wait(&wake, &lock);
	pthread_mutex_unlock(&lock);
	inspect_worker();
	q = state(); CHECK(q.animation_task);
	for (int i = 0; i < 3; i++) {
		put("scene", "2"); inspect_worker();
		CHECK(sched_getscheduler(0) == SCHED_FIFO && worker_policy == SCHED_FIFO);
		CHECK(!sched_getaffinity(0, sizeof(mask), &mask) && CPU_COUNT(&mask) == 1 && CPU_ISSET(7, &mask));
		CHECK(CPU_COUNT(&worker_affinity) == 1 && CPU_ISSET(7, &worker_affinity) && worker_cpu == 7);
		put("scene", "0"); inspect_worker();
		CHECK(sched_getscheduler(0) == original_policy && worker_policy == original_policy);
		CHECK(!sched_getaffinity(0, sizeof(mask), &mask) && CPU_EQUAL(&mask, &original));
		CHECK(CPU_EQUAL(&worker_affinity, &original));
	}
	pthread_mutex_lock(&lock); command = -1; pthread_cond_broadcast(&wake); pthread_mutex_unlock(&lock);
	CHECK(!pthread_join(thread, NULL));
	close(probe);
	printf("TRAN-SCHED client cases=%u result=0\n", cases);
	return 0;
}
