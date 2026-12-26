// SPDX-License-Identifier: GPL-2.0-only
/* Minimal Linux arm64 PID 1 for the isolated QEMU boot test. */
#include "modules.h"

static long call(long nr, long a, long b, long c, long d, long e)
{
	register long x8 asm("x8") = nr;
	register long x0 asm("x0") = a;
	register long x1 asm("x1") = b;
	register long x2 asm("x2") = c;
	register long x3 asm("x3") = d;
	register long x4 asm("x4") = e;

	asm volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4) : "memory", "cc");
	return x0;
}

static void line(const char *a, const char *b, const char *c)
{
	const char *parts[] = {"X6833B-QEMU ", a, b, c};
	char buf[256];
	unsigned int i, n = 0;

	for (i = 0; i < 4; i++)
		while (*parts[i] && n < sizeof(buf) - 1)
			buf[n++] = *parts[i]++;
	buf[n++] = '\n';
	call(64, 1, (long)buf, n, 0, 0); /* write */
}

static void load(const char *path)
{
	char rc[24], *p = rc + sizeof(rc);
	long fd = call(56, -100, (long)path, 0, 0, 0); /* openat */
	long err = fd;

	if (fd >= 0) {
		err = call(273, fd, (long)"", 0, 0, 0); /* finit_module */
		call(57, fd, 0, 0, 0, 0);
	}
	if (err == 0) {
		line("loaded ", path, "");
		return;
	}
	*--p = 0;
	err = -err;
	do {
		*--p = '0' + err % 10;
		err /= 10;
	} while (err);
	*--p = ' ';
	line("errno ", path, p);
}

__attribute__((noreturn)) void _start(void)
{
	char uts[6][65];
	unsigned int i;

	if (call(172, 0, 0, 0, 0, 0) != 1)
		call(93, 1, 0, 0, 0, 0); /* exit if launched outside PID 1 */
	if (call(160, (long)uts, 0, 0, 0, 0) != 0)
		goto stop;
	line("pid=1 arch=", uts[4], "");
	line("uname=", uts[2], "");
	if (call(40, (long)"proc", (long)"/proc", (long)"proc", 0, 0) ||
	    call(40, (long)"sysfs", (long)"/sys", (long)"sysfs", 0, 0))
		goto stop;
	line("proc+sysfs mounted", "", "");
	for (i = 0; module_paths[i]; i++)
		load(module_paths[i]);
	line("done", "", "");
stop:
	/* Only the host harness stops this VM. */
	for (;;)
		call(73, 0, 0, 0, 0, 0); /* ppoll */
}
