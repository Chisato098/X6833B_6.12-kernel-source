// SPDX-License-Identifier: GPL-2.0-only
/* Stock audio HAL contract with no ADSP cores and both RV nodes disabled. */
#include <nolibc.h>

#define SEND_MSG 0x40046900U
#define INIT_DSP 0x40046914U
#define REG_DMA 0x40046915U
#define PAGE 4096
#define CHECK(test) check(!!(test), __LINE__)

struct task {
	uint32_t dsp;
	uint8_t supported, adsp, scp, ctrl;
};

static void check(int ok, int line)
{
	if (!ok) {
		printf("AUDIO-FAIL:%d errno=%d\n", line, errno);
		exit(1);
	}
}

int main(int argc, char **argv)
{
	static const uint8_t ids[33] = {
		2, 0, 2, 2, 2, 0, 0, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
		2, 2, 2, 2, 2, 2, 2, 2, 2, 4, 2, 6, 2, 2, 0, 4,
	};
	static const uint8_t ctrl[] = {31, 34, 27, 28, 32, 34, 34};
	uint32_t region[5] = {0, 0, 128, 128, 0xffffffffU};
	uint8_t msg[112] = {0x88, 0x88, 0, 0x20};
	struct task *tasks;
	int fd = open("/dev/audio_ipi", O_RDWR);
	int rv = argc == 2 && !strcmp(argv[1], "rv");
	char *page;

	CHECK(fd >= 0);
	page = mmap(NULL, 2 * PAGE, PROT_READ | PROT_WRITE,
		    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(page != MAP_FAILED);
	CHECK(!syscall(__NR_mprotect, page + PAGE, PAGE, PROT_NONE));
	tasks = (struct task *)(page + PAGE - 264);
	CHECK(sizeof(*tasks) == 8);
	for (int pass = 0; pass < 3; pass++) {
		memset(page, 0x7e, PAGE);
		CHECK(!ioctl(fd, INIT_DSP, tasks));
		CHECK(page[PAGE - 265] == 0x7e);
		for (int i = 0; i < 33; i++) {
			CHECK(tasks[i].dsp == ids[i] && tasks[i].ctrl == ctrl[ids[i]]);
			int enabled = rv && ids[i] == 4;

			CHECK(tasks[i].supported == enabled && !tasks[i].adsp &&
			      tasks[i].scp == enabled);
		}
	}
	CHECK(ioctl(fd, INIT_DSP, (char *)tasks + 1) == -1 && errno == EFAULT);
	CHECK(ioctl(fd, INIT_DSP, NULL) == -1 && errno == EFAULT);
	CHECK(ioctl(fd, INIT_DSP ^ 0x10000, tasks) < 0 && errno == ENOTTY);
	CHECK(ioctl(fd, REG_DMA, page + PAGE - 19) < 0 && errno == EFAULT);
	CHECK(ioctl(fd, REG_DMA, NULL) < 0 && errno == EFAULT);
	if (!rv)
		CHECK(!read(fd, msg, sizeof(msg)));
	for (int i = 33; i <= 255; i++) {
		region[1] = 0x100 | i;
		CHECK(ioctl(fd, REG_DMA, region) < 0 && errno == EINVAL);
		msg[2] = i;
		CHECK(ioctl(fd, SEND_MSG, msg) < 0 && errno == EINVAL);
	}
	for (int i = 26; i <= 32; i++) {
		if (rv && ids[i] == 4)
			continue;
		region[1] = 0x100 | i;
		CHECK(ioctl(fd, REG_DMA, region) < 0 && errno == ENODEV);
	}
	if (rv) {
		region[1] = 0x100 | 26;
		CHECK(!ioctl(fd, REG_DMA, region));
		CHECK(ioctl(fd, REG_DMA, region) < 0 && errno == EEXIST);
		msg[2] = 26;
		msg[5] = 1;
		msg[6] = 0x7d;
		msg[7] = 0x27;
		CHECK(!ioctl(fd, SEND_MSG, msg));
		CHECK(msg[2] == 26 && msg[5] == 2 && msg[8] == 1);
		region[1] = 26;
		CHECK(!ioctl(fd, REG_DMA, region));
		CHECK(ioctl(fd, REG_DMA, region) < 0 && errno == ENODEV);
		printf("RV-DMA:%d\n", (int)sizeof(void *) * 8);
	}
	CHECK(!munmap(page, 2 * PAGE));
	CHECK(!close(fd));
	printf("AUDIO-OK:%d 33 scenes, 264 bytes, 223 rejected IDs\n", (int)sizeof(void *) * 8);
	return 0;
}
