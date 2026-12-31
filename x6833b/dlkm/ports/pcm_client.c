// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the real ALSA control, PCM, copy, period and hw_free paths on virt. */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <sound/asound.h>

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "PCM-FAIL:%d %s: %s\n", __LINE__, #cond, strerror(errno)); \
		exit(1); \
	} \
} while (0)

static void number(struct snd_pcm_hw_params *hw, unsigned int param, unsigned int n)
{
	struct snd_interval *range = &hw->intervals[param - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];

	range->min = range->max = n;
	range->integer = 1;
}

static void event(const char *name)
{
	int fd = open("/sys/module/virt_speaker/parameters/test", O_WRONLY);

	CHECK(fd >= 0);
	CHECK(write(fd, name, strlen(name)) == (ssize_t)strlen(name));
	CHECK(!close(fd));
}

static void controls(void)
{
	static const char * const routes[] = { "dl", "ul", "iv" };
	int fd = open("/dev/ctl", O_RDWR);

	CHECK(fd >= 0);
	for (int i = 0; i < 3; i++) {
		struct snd_ctl_elem_value val = {};

		val.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
		snprintf((char *)val.id.name, sizeof(val.id.name), "mtk_scp_spk_%s_scenario",
			 routes[i]);
		CHECK(!ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &val) && !val.value.integer.value[0]);
		val.value.integer.value[0] = 1;
		CHECK(!ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &val));
		val.value.integer.value[0] = 0;
		CHECK(!ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &val) && val.value.integer.value[0]);
	}
	CHECK(!close(fd));
}

int main(void)
{
	struct snd_pcm_hw_params hw = { .rmask = UINT_MAX };
	struct snd_pcm_sw_params sw = {
		.period_step = 1, .avail_min = 256, .xfer_align = 1,
		.start_threshold = 1024, .stop_threshold = 1024,
	};
	struct snd_pcm_status status;
	unsigned char pcm[2048];
	int fd;

	controls();
	fd = open("/dev/pcm", O_WRONLY | O_NONBLOCK);
	CHECK(fd >= 0);
	hw.masks[SNDRV_PCM_HW_PARAM_ACCESS].bits[0] = 1U << SNDRV_PCM_ACCESS_RW_INTERLEAVED;
	hw.masks[SNDRV_PCM_HW_PARAM_FORMAT].bits[0] = 1U << SNDRV_PCM_FORMAT_S16_LE;
	hw.masks[SNDRV_PCM_HW_PARAM_SUBFORMAT].bits[0] = 1U << SNDRV_PCM_SUBFORMAT_STD;
	for (int i = 0; i <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; i++)
		hw.intervals[i].max = UINT_MAX;
	number(&hw, SNDRV_PCM_HW_PARAM_CHANNELS, 2);
	number(&hw, SNDRV_PCM_HW_PARAM_RATE, 48000);
	number(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 256);
	number(&hw, SNDRV_PCM_HW_PARAM_PERIODS, 4);
	CHECK(!ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw));
	CHECK(!ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw));
	CHECK(!ioctl(fd, SNDRV_PCM_IOCTL_PREPARE));
	for (unsigned int i = 0; i < sizeof(pcm); i++)
		pcm[i] = i ^ 0x5a;
	CHECK(write(fd, pcm, sizeof(pcm)) == sizeof(pcm));
	CHECK(!ioctl(fd, SNDRV_PCM_IOCTL_START));
	event("period");
	CHECK(!ioctl(fd, SNDRV_PCM_IOCTL_STATUS, &status));
	CHECK(status.state == SNDRV_PCM_STATE_RUNNING && status.hw_ptr == 256 &&
	      status.appl_ptr == 512 && status.delay == 256);
	CHECK(!ioctl(fd, SNDRV_PCM_IOCTL_DROP));
	CHECK(!ioctl(fd, SNDRV_PCM_IOCTL_HW_FREE));
	CHECK(!close(fd));
	event("closed");
	puts("PCM-OK: 48000 Hz stereo S16_LE, 512 frames written, 256 consumed");
	return 0;
}
