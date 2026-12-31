// SPDX-License-Identifier: GPL-2.0-only
/* Exercise both camera channels only on the RAM adapter. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "flashlight.h"

#define CHECK(v) do { if (!(v)) { fprintf(stderr, "TORCH-FAIL:%d errno=%d\n", __LINE__, errno); exit(1); } } while (0)

static int request(int fd, int type, unsigned int cmd, int val)
{
	struct flashlight_user_arg arg = { type, 1, val };

	CHECK(ioctl(fd, cmd, &arg) == 0);
	return arg.arg;
}

static int reg(const char *name)
{
	char path[128];
	int val;
	FILE *f;

	snprintf(path, sizeof(path), "/sys/module/torch_virt/parameters/%s", name);
	f = fopen(path, "r");
	CHECK(f && fscanf(f, "%d", &val) == 1 && !fclose(f));
	return val;
}

int main(void)
{
	struct flashlight_user_arg invalid = { 0, 1, 0 };
	char model[32] = {};
	int fd, type, i;

	fd = open("/proc/device-tree/model", O_RDONLY);
	CHECK(fd >= 0 && read(fd, model, sizeof(model)) == sizeof("linux,dummy-virt"));
	CHECK(!memcmp(model, "linux,dummy-virt", sizeof("linux,dummy-virt")) && !close(fd));
	CHECK(!reg("hwen") && !reg("errors"));
	fd = open("/dev/flashlight", O_RDWR);
	CHECK(fd >= 0);
	CHECK(ioctl(fd, FLASH_IOC_GET_DUTY_NUMBER, &invalid) == -1 && errno == EINVAL);
	for (type = 1; type <= 2; type++) {
		int main = type == 1, n = main ? 30 : 2;

		request(fd, type, FLASHLIGHTIOC_X_SET_DRIVER, 1);
		CHECK(request(fd, type, FLASH_IOC_GET_DUTY_NUMBER, -1) == n);
		for (i = 0; i < n; i++)
			CHECK(request(fd, type, FLASH_IOC_GET_DUTY_CURRENT, i) ==
			      (main ? 32 + 65 * i : 200 + 400 * i));
		CHECK(request(fd, type, FLASH_IOC_GET_HW_FAULT, 0) == -EAGAIN);
		request(fd, type, FLASH_IOC_SET_TIME_OUT_TIME_MS, 0);
		request(fd, type, FLASH_IOC_SET_DUTY, 0);
		CHECK(!reg("hwen"));
		request(fd, type, FLASH_IOC_SET_ONOFF, 1);
		CHECK(reg("hwen") && reg("timing") == 15 && reg("enable") == (main ? 10 : 9));
		CHECK(reg(main ? "main_level" : "sub_level") == (main ? 15 : 127));
		CHECK(request(fd, type, FLASH_IOC_GET_HW_FAULT, 0) == 0x12);
		CHECK(request(fd, type, FLASH_IOC_GET_HW_FAULT2, 0) == 0x34);
		request(fd, type, FLASH_IOC_SET_ONOFF, 0);
		CHECK(!reg("hwen"));
		request(fd, type, FLASH_IOC_SET_TIME_OUT_TIME_MS, 200);
		request(fd, type, FLASH_IOC_SET_DUTY, n - 1);
		request(fd, type, FLASH_IOC_SET_ONOFF, 1);
		CHECK(reg("enable") == (main ? 14 : 13));
		for (i = 0; i < 100 && reg("hwen"); i++)
			usleep(10000);
		CHECK(!reg("enable") && !reg("hwen") && !reg("errors"));
		request(fd, type, FLASHLIGHTIOC_X_SET_DRIVER, 0);
		printf("TORCH-OK:%zu:%d:%d\n", sizeof(void *) * 8, type, n);
	}
	CHECK(!close(fd));
	return 0;
}
