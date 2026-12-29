// SPDX-License-Identifier: GPL-2.0-only
/* AArch64 PID 1 for the diskless QEMU test. Compiled only into a test initrd. */
#include "paths.h"

static long sys(long id, long a, long b, long c, long d, long e)
{
	register long x8 asm("x8") = id;
	register long x0 asm("x0") = a;
	register long x1 asm("x1") = b;
	register long x2 asm("x2") = c;
	register long x3 asm("x3") = d;
	register long x4 asm("x4") = e;
	asm volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4) : "memory", "cc");
	return x0;
}

static long open_ro(const char *name)
{
	return sys(56, -100, (long)name, 0, 0, 0);
}

static void close_fd(long fd)
{
	sys(57, fd, 0, 0, 0, 0);
}

static void logrc(const char *what, const char *path, long rc)
{
	const char *parts[] = {"DLKM ", what, " ", path, " "};
	char b[320], num[32];
	int n = 0, j = 0;
	for (int i = 0; i < 5; i++)
		while (*parts[i] && n < 280)
			b[n++] = *parts[i]++;
	if (rc < 0) {
		b[n++] = '-';
		rc = -rc;
	}
	do {
		num[j++] = '0' + rc % 10;
		rc /= 10;
	} while (rc);
	while (j)
		b[n++] = num[--j];
	b[n++] = '\n';
	sys(64, 1, (long)b, n, 0, 0);
}

static long mount_fs(const char *dev, const char *to, const char *type, long flags)
{
	long rc = sys(40, (long)dev, (long)to, (long)type, flags, 0);
	logrc("mount", to, rc);
	return rc;
}

static void load(const char *name)
{
	logrc("attempt", name, 0);
	long fd = open_ro(name), rc = fd;
	if (fd >= 0) {
		rc = sys(273, fd, (long)"", 0, 0, 0); /* finit_module */
		close_fd(fd);
	}
	logrc("finit", name, rc);
}

static int android(void)
{
	static char buf[16385];
	static const char *av[320] = {"/vendor/bin/modprobe", "-v", "-a", "-d", "/vendor/lib/modules"};
	const char *env[] = {"PATH=/vendor/bin", "LD_LIBRARY_PATH=/system/lib64", 0};
	int n = 5, status = 0;
	long fd = open_ro("/vendor/lib/modules/modules.load");
	long sz = sys(63, fd, (long)buf, sizeof(buf)-1, 0, 0);
	close_fd(fd);
	if (sz <= 0 || sz >= (long)sizeof(buf)-1 || buf[sz-1] != '\n')
		return -1;
	char *start = buf;
	for (long i = 0; i < sz; i++) {
		if (buf[i] != '\n')
			continue;
		if (n >= 319 || start == &buf[i])
			return -2;
		buf[i] = '\0';
		av[n++] = start;
		start = &buf[i+1];
	}
	logrc("modprobe", "argc_modules", n-5);
	long pid = sys(220, 17, 0, 0, 0, 0); /* clone(SIGCHLD) */
	if (pid == 0) {
		long rc = sys(221, (long)av[0], (long)av, (long)env, 0, 0);
		logrc("execve", av[0], rc);
		sys(93, 127, 0, 0, 0, 0);
	}
	if (pid < 0 || sys(260, pid, (long)&status, 0, 0, 0) != pid)
		return -3;
	return (status & 127) ? -(status & 127) : status >> 8;
}

static void inventory(void)
{
	static char buf[8192];
	long fd = open_ro("/proc/modules"), got;
	logrc("proc", "begin", 0);
	while ((got = sys(63, fd, (long)buf, sizeof(buf), 0, 0)) > 0)
		sys(64, 1, (long)buf, got, 0, 0);
	close_fd(fd);
	logrc("proc", "end", got);
}

__attribute__((noreturn)) void _start(void)
{
	char uts[6][65];
	if (sys(172, 0, 0, 0, 0, 0) != 1)
		sys(93, 1, 0, 0, 0, 0);
	if (sys(160, (long)uts, 0, 0, 0, 0))
		goto stop;
	logrc("kernel", uts[2], 0);
	if (mount_fs("proc", "/proc", "proc", 0) || mount_fs("sysfs", "/sys", "sysfs", 0))
		goto stop;
	for (int i = 0; early[i]; i++)
		load(early[i]);
	long file = open_ro("/candidate.img"), loop = open_ro("/dev/loop0");
	long rc = sys(29, loop, 0x4c00, file, 0, 0); /* LOOP_SET_FD, read-only file */
	logrc("loop", "/candidate.img", rc);
	if (rc || mount_fs("/dev/loop0", "/vendor_dlkm", "ext4", 1))
		goto stop;
	close_fd(loop);
	close_fd(file);
	if (use_toolbox)
		logrc("modprobe", "exit", android());
	else
		for (int i = 0; second[i]; i++)
			load(second[i]);
	for (int i = 0; late[i]; i++)
		load(late[i]);
	inventory();
	logrc("run", "done", 0);
stop:
	logrc("run", "stop", 0);
	for (;;)
		sys(73, 0, 0, 0, 0, 0);
}
