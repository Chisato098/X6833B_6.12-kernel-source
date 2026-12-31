// SPDX-License-Identifier: GPL-2.0-only
/* Only use in the cal-virt guest; the EEPROM contents here are synthetic. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
	printf("CAL-FAIL:%d errno=%d\n", __LINE__, errno); exit(1); } } while (0)
#define SELECT_SENSOR _IOW('i', 10, uint32_t)

static void trial(unsigned int slot, uint32_t id, size_t size)
{
	uint32_t other = slot ? 0x566442 : 0x1631;
	unsigned char data[16384];
	const char *path = slot ? "/dev/camera_eeprom1" : "/dev/camera_eeprom0";
	int fd = open(path, O_RDWR);
	size_t i;

	CHECK(fd >= 0);
	CHECK(read(fd, data, 1) < 0 && errno == ENODEV);
	CHECK(ioctl(fd, SELECT_SENSOR, &id) == 0);
	CHECK(lseek(fd, 0, SEEK_END) == size);
	CHECK(lseek(fd, 0, SEEK_SET) == 0);
	CHECK(read(fd, data, size) == size);
	for (i = 0; i < size; i++)
		CHECK(data[i] == (uint8_t)((0x50 + slot) ^ i ^ (i >> 8)));
	CHECK(lseek(fd, -1, SEEK_END) == size - 1);
	CHECK(read(fd, data, 2) < 0 && errno == EINVAL);
	CHECK(read(fd, data, 1) == 1);
	CHECK(lseek(fd, 0x123, SEEK_SET) == 0x123);
	CHECK(read(fd, data, 7) < 0 && errno == EIO);
	CHECK(lseek(fd, 0, SEEK_CUR) == 0x123);
	CHECK(ioctl(fd, SELECT_SENSOR, &other) < 0 && errno == ENODEV);
	CHECK(read(fd, data, 1) < 0 && errno == ENODEV);
	CHECK(close(fd) == 0);
	printf("CAL-OK:%zu:%x:%zu\n", sizeof(void *) * 8, id, size);
}

int main(void)
{
	trial(0, 0x566442, 16384);
	trial(1, 0x1631, 8192);
	trial(1, 0x1634, 8192);
	return 0;
}
