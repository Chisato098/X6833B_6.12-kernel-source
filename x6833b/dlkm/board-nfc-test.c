// SPDX-License-Identifier: GPL-2.0-only
/* Only run in the board-io.c fixture. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

int main(void)
{
	const unsigned char request[] = { 0x20, 0, 1, 0 };
	const unsigned char reply[] = { 0x40, 0, 1, 0 };
	unsigned char buf[sizeof(reply)];
	int fd = open("/dev/pn553", O_RDWR | O_NONBLOCK);

	assert(fd >= 0);
	assert(ioctl(fd, 0x4004e901, 1) == 0);
	assert(read(fd, buf, sizeof(buf)) == -1 && errno == EAGAIN);
	assert(write(fd, request, sizeof(request)) == sizeof(request));
	assert(read(fd, buf, sizeof(buf)) == sizeof(buf));
	assert(!memcmp(buf, reply, sizeof(buf)));
	assert(read(fd, buf, sizeof(buf)) == -1 && errno == EAGAIN);
	assert(ioctl(fd, 0x4004e901, 0) == 0);
	assert(write(fd, request, sizeof(request)) == -1);
	assert(!close(fd));
	return 0;
}
