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
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define CHECK(x) do { cases++; if (!(x)) { \
	fprintf(stderr, "TRAN-SCHED FAIL line=%d expr=%s errno=%d\n", __LINE__, #x, errno); \
	exit(1); } } while (0)
static unsigned int cases;
static int probe;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static int ready, command, finished, worker_policy, worker_cpu, worker_errno;
static pid_t worker_tid;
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

static void *render(void *name)
{
	struct tran_sched_query q;
	int next;

	if (prctl(PR_SET_NAME, name))
		exit(2);
	pthread_mutex_lock(&lock);
	worker_tid = syscall(SYS_gettid);
	ready = 1;
	pthread_cond_broadcast(&wake);
	for (;;) {
		while (command == finished)
			pthread_cond_wait(&wake, &lock);
		next = command;
		if (next < 0)
			break;
		/* Discovery must come from the genuine wakeup hook, not a test call. */
		worker_errno = ioctl(probe, TRAN_SCHED_QUERY, &q) ? errno : 0;
		if (!worker_errno && !q.animation_task)
			worker_errno = ENOENT;
		worker_policy = sched_getscheduler(0);
		worker_cpu = sched_getcpu();
		if (sched_getaffinity(0, sizeof(worker_affinity), &worker_affinity))
			worker_errno = errno;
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
	if (worker_errno)
		errno = worker_errno;
	CHECK(!worker_errno);
	pthread_mutex_unlock(&lock);
}

/* A condition variable may be signalled before its waiter leaves the run
 * queue. In that case try_to_wake_up() legitimately skips the discovery
 * hook. Observe the first blocked wait on a common CPU, then release it.
 */
static int blocked(pid_t tid)
{
	char path[64], buf[256], *end;
	ssize_t len;
	int fd;

	snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	len = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (len < 1)
		return 0;
	buf[len] = '\0';
	end = strrchr(buf, ')');
	return end && !strncmp(end, ") S ", 4);
}

static void animation_pair(const char *leader, char *render_name, int cpu,
			   const cpu_set_t *original, int policy)
{
	static const char * const scenes[] = { "2", "3", "6" };
	int boosted = cpu == 7 ? SCHED_FIFO : policy;
	cpu_set_t mask;
	pthread_t thread;

	ready = command = finished = 0;
	CPU_ZERO(&mask);
	CPU_SET(0, &mask);
	CHECK(!sched_setaffinity(0, sizeof(mask), &mask));
	CHECK(!prctl(PR_SET_NAME, leader));
	CHECK(!pthread_create(&thread, NULL, render, render_name));
	pthread_mutex_lock(&lock);
	while (!ready)
		pthread_cond_wait(&wake, &lock);
	pthread_mutex_unlock(&lock);
	for (int i = 0; i < 500 && !blocked(worker_tid); i++)
		usleep(1000);
	CHECK(blocked(worker_tid));
	inspect_worker();
	CHECK(state().animation_task);
	CHECK(worker_cpu == 0 && CPU_EQUAL(&worker_affinity, &mask));
	CHECK(!sched_setaffinity(0, sizeof(*original), original));
	CHECK(!sched_setaffinity(worker_tid, sizeof(*original), original));
	for (unsigned int i = 0; i < ARRAY_SIZE(scenes); i++) {
		put("scene", scenes[i]);
		inspect_worker();
		CHECK(sched_getscheduler(0) == boosted && worker_policy == boosted);
		CHECK(!sched_getaffinity(0, sizeof(mask), &mask));
		CHECK(CPU_COUNT(&mask) == 1 && CPU_ISSET(cpu, &mask));
		CHECK(CPU_EQUAL(&worker_affinity, &mask) && worker_cpu == cpu);
		put("scene", "0");
		inspect_worker();
		CHECK(sched_getscheduler(0) == policy && worker_policy == policy);
		CHECK(!sched_getaffinity(0, sizeof(mask), &mask) && CPU_EQUAL(&mask, original));
		CHECK(CPU_EQUAL(&worker_affinity, original));
	}
	/* A later affinity choice must survive scene release. Limit the worker
	 * alone and make sure a second boost cannot widen that mask either.
	 */
	put("scene", "2");
	CPU_ZERO(&mask);
	CPU_SET(0, &mask);
	CHECK(!sched_setaffinity(worker_tid, sizeof(mask), &mask));
	put("scene", "0");
	inspect_worker();
	CHECK(CPU_EQUAL(&worker_affinity, &mask) && worker_policy == policy);
	put("scene", "3");
	inspect_worker();
	CHECK(CPU_EQUAL(&worker_affinity, &mask) && worker_cpu == 0);
	CHECK(worker_policy == boosted && sched_getscheduler(0) == boosted);
	/* Exit during an active scene. The next scene must ignore the stale
	 * pair, and restoration must still run for the live leader.
	 */
	pthread_mutex_lock(&lock);
	command = -1;
	pthread_cond_broadcast(&wake);
	pthread_mutex_unlock(&lock);
	CHECK(!pthread_join(thread, NULL));
	put("scene", "0");
	put("scene", "6");
	CHECK(sched_getscheduler(0) == policy);
	CHECK(!sched_getaffinity(0, sizeof(mask), &mask) && CPU_EQUAL(&mask, original));
	put("scene", "0");
	printf("TRAN-SCHED pair=%s cpu=%d scenes=2,3,6 restored=1 exit=1\n", leader, cpu);
}

int main(void)
{
	struct tran_sched_query q;
	struct sched_param original_param;
	cpu_set_t original, mask;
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
	animation_pair("ion.XOSLauncher", "RenderThread", 7, &original, original_policy);
	animation_pair("surfaceflinger", "RenderEngine", 6, &original, original_policy);
	close(probe);
	printf("TRAN-SCHED client cases=%u result=0\n", cases);
	return 0;
}
