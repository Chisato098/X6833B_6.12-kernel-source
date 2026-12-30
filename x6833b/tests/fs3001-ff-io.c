// SPDX-License-Identifier: GPL-2.0-only
/* Real evdev upload/play/erase/flush, only on the guarded RAM-I2C fixture. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "fs3001_stream.h"
#include "fshaptic3001_reg.h"

#define PARAMS "/sys/module/fs3001_lifecycle_test/parameters/"
#define ATTRIBUTES "/sys/class/leds/foursemi_vibrator/vibrator/"
#define BRIGHTNESS "/sys/class/leds/foursemi_vibrator/brightness"
static __thread unsigned int cases __attribute__((aligned(64)));
static char snapshot[768];

static void check(int result, const char *name)
{
	cases++;
	if (!result) {
		fprintf(stderr, "FS3001-FF FAIL %s errno=%d status=%s\n", name, errno, snapshot);
		exit(1);
	}
}

static void text(const char *path, char *buffer, size_t size)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t count;

	check(fd >= 0, path);
	count = read(fd, buffer, size - 1);
	check(count > 0, "read sysfs");
	buffer[count] = 0;
	check(!close(fd), "close sysfs");
}

static void setting(const char *name, int value)
{
	char path[192], buffer[32];
	int fd, length;

	snprintf(path, sizeof(path), PARAMS "%s", name);
	length = snprintf(buffer, sizeof(buffer), "%d", value);
	fd = open(path, O_WRONLY | O_CLOEXEC);
	check(fd >= 0, path);
	check(write(fd, buffer, length) == length, "write fixture setting");
	check(!close(fd), "close fixture setting");
}

static void status(int wait)
{
	text(wait ? PARAMS "ff_sync" : PARAMS "ff_status", snapshot, sizeof(snapshot));
}

static long value(const char *key)
{
	char match[48];
	const char *where;

	snprintf(match, sizeof(match), "%s=", key);
	where = strstr(snapshot, match);
	check(where != NULL, "status field");
	return strtol(where + strlen(match), NULL, 10);
}

static uint64_t milliseconds(void)
{
	struct timespec time;

	check(!clock_gettime(CLOCK_MONOTONIC, &time), "monotonic time");
	return time.tv_sec * 1000ULL + time.tv_nsec / 1000000;
}

static void waiting(void)
{
	uint64_t deadline = milliseconds() + 1000;

	do {
		status(0);
		if (value("waiting"))
			return;
		check(milliseconds() < deadline, "RTP reached cancellable FIFO wait");
		usleep(1000);
	} while (1);
}

static struct ff_effect constant(int length)
{
	struct ff_effect effect = { .type = FF_CONSTANT, .id = -1 };

	effect.replay.length = length;
	effect.u.constant.level = 0x7fff;
	return effect;
}

static struct ff_effect periodic(int16_t *data)
{
	struct ff_effect effect = { .type = FF_PERIODIC, .id = -1 };

	effect.u.periodic.waveform = FF_CUSTOM;
	effect.u.periodic.custom_len = 3;
	effect.u.periodic.custom_data = data;
	effect.u.periodic.magnitude = 0x7fff;
	return effect;
}

static void event(int fd, int code, int count)
{
	struct input_event request = { .type = EV_FF, .code = code, .value = count };

	check(write(fd, &request, sizeof(request)) == sizeof(request), "evdev FF event");
}

static void request_path(const char *path, const char *request, int error)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	ssize_t result;

	check(fd >= 0, path);
	result = write(fd, request, strlen(request));
	if (error)
		check(result < 0 && errno == error, "failed control is not a successful no-op");
	else
		check(result == (ssize_t)strlen(request), "real control command accepted");
	check(!close(fd), "close control attribute");
}

static void attribute_request(const char *name, const char *request, int error)
{
	char path[256];

	snprintf(path, sizeof(path), ATTRIBUTES "%s", name);
	request_path(path, request, error);
}

static void audio_request(const char *request, int error)
{
	attribute_request("haptic_audio", request, error);
}

static void attribute_read_error(const char *name, int error)
{
	char path[256], buffer[4096];
	int fd;

	snprintf(path, sizeof(path), ATTRIBUTES "%s", name);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	check(fd >= 0, "open failing hardware attribute");
	check(read(fd, buffer, sizeof(buffer)) < 0 && errno == error, "hardware read error propagated");
	check(!close(fd), "close failing hardware attribute");
}

static void wait_state(int state, int go)
{
	uint64_t deadline = milliseconds() + 1000;

	do {
		status(0);
		if (value("state") == state && value("go") == go)
			return;
		check(milliseconds() < deadline, "bounded shared-worker control completion");
		usleep(1000);
	} while (1);
}

static void control_tests(int fd, int effect_id)
{
	static const struct { const char *name, *request; int error; } invalid[] = {
		{ "seq", "0 100000001", ERANGE }, { "seq", "8 1", EINVAL },
		{ "loop", "0 10", ERANGE }, { "index", "256", ERANGE },
		{ "cont_drv_lvl", "1 2 extra", EINVAL }, { "cont_drv_time", "1 100", ERANGE },
		{ "brk_times", "100", ERANGE }, { "register", "100 1", ERANGE },
		{ "register", "10 2", EOPNOTSUPP }, { "register", "12 1", EOPNOTSUPP },
		{ "register", "e0 1", EOPNOTSUPP }, { "state", "1", EOPNOTSUPP },
		{ "registers", "5f01 ffff ffff ffff ffff ffff ffff ffff ffff 1201", EOPNOTSUPP },
		{ "debug_enable", "100000000", ERANGE }, { "auto_brake", "2", ERANGE },
		{ "effect_id", "80", ERANGE }, { "buf_size", "0", ERANGE },
		{ "Qos_time", "2147483648", ERANGE },
	};
	struct ff_effect busy = constant(1000);
	char buffer[128];
	long starts, generation;
	uint64_t deadline, before;
	pid_t child;
	int child_status, stream;

	for (unsigned int i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
		attribute_request(invalid[i].name, invalid[i].request, invalid[i].error);
	attribute_request("seq", "0 3", 0);
	text(ATTRIBUTES "seq", buffer, sizeof(buffer));
	check(strstr(buffer, "seq1: 0x03") != NULL, "real sequencer sysfs write/readback");
	setting("fail_register", FS3001_GAINCFG);
	attribute_read_error("gain", EREMOTEIO);
	setting("fail_register", -1);
	setting("write_fail_register", FS3001_DRVCFG2);
	attribute_request("cont_drv_lvl", "20 30", EREMOTEIO);
	setting("write_fail_register", -1);
	setting("reload", 1);
	attribute_request("register", "5f 60", 0);
	text(ATTRIBUTES "gain", buffer, sizeof(buffer));
	check(!strcmp(buffer, "0x60\n"), "actual bounded raw register transaction");

	/* Hold a real sysfs I2C write, then publish evdev from another process.
	 * The driver must reject atomically instead of waiting on that I2C mutex.
	 */
	setting("control_block_register", FS3001_WFSCFG1);
	child = fork();
	check(child >= 0, "fork blocked-control writer");
	if (!child) {
		attribute_request("seq", "0 2", 0);
		_exit(0);
	}
	deadline = milliseconds() + 1000;
	do {
		text(PARAMS "control_blocked", buffer, sizeof(buffer));
		if (buffer[0] == 'Y')
			break;
		check(milliseconds() < deadline, "actual sysfs transaction reached I2C");
		usleep(1000);
	} while (1);
	status(0);
	check(value("control") == 1, "atomic producer gate published during sysfs");
	starts = value("starts");
	generation = value("generation");
	check(ioctl(fd, EVIOCSFF, &busy) < 0 && errno == EBUSY, "FF upload rejects destructive sysfs");
	/* Linux evdev_write()/input_ff_event() drops ff->playback()'s -EBUSY, so
	 * verify non-sleeping injection plus unchanged driver playback state here
	 * (the kernel fixture asserts the -EBUSY return value directly).
	 */
	before = milliseconds();
	event(fd, effect_id, 1);
	check(milliseconds() - before < 400, "FF control refusal is non-sleeping");
	status(0);
	check(value("control") == 1 && !value("state") && value("active") == -1 &&
	      !value("go") && value("starts") == starts && value("generation") == generation,
	      "FF cannot race destructive sysfs");
	setting("control_block_register", -1);
	setting("control_release", 1);
	check(waitpid(child, &child_status, 0) == child && WIFEXITED(child_status) &&
	      !WEXITSTATUS(child_status), "blocked real sysfs write completes after supplier release");
	status(1);
	check(!value("control"), "control owner released");
	event(fd, effect_id, 1);
	status(1);
	attribute_request("reset", "1", EBUSY);
	attribute_request("seq", "0 1", EBUSY);
	attribute_read_error("f0", EBUSY);
	event(fd, effect_id, 0);
	status(1);

	request_path(BRIGHTNESS, "1", 0);
	wait_state(1, 1);
	check(value("active") == -1 && value("mode") == 0, "LED uses configured RAM sequence and common owner");
	attribute_request("seq", "0 1", EBUSY);
	request_path(BRIGHTNESS, "0", 0);
	wait_state(0, 0);
	attribute_request("duration", "500", 0);
	attribute_request("cont", "1", 0);
	wait_state(1, 1);
	/* GO precedes timer arming in the same worker. Sample the settled state. */
	status(1);
	check(value("wake") == 1 && value("timer") == 1, "continuous control owns wakeup/timer");
	attribute_request("cont", "0", 0);
	wait_state(0, 0);

	setting("fail_register", FS3001_BWAVCTRL);
	attribute_request("reset", "1", EREMOTEIO);
	status(0);
	check(!value("hardware") && !value("ram_ready") && !value("control"), "failed reset withdraws hardware readiness");
	attribute_read_error("gain", EAGAIN);
	starts = value("starts");
	generation = value("generation");
	event(fd, effect_id, 1);
	status(1);
	check(!value("hardware") && !value("ram_ready") && !value("state") &&
	      value("active") == -1 && !value("go") && value("starts") == starts &&
	      value("generation") == generation, "FF cannot reuse pre-reset RAM");
	stream = open("/proc/tiktap_buf", O_RDWR | O_CLOEXEC);
	check(stream >= 0, "open stream after failed reset");
	check(write(stream, "S", 1) < 0 && errno == EAGAIN, "stream cannot start after failed reinitialization");
	check(!close(stream), "close failed-reset stream handle");
	setting("fail_register", -1);
	attribute_request("reset", "1", 0);
	status(0);
	check(value("hardware") == 1 && !value("ram_ready"), "successful reset reprograms hardware but not imaginary RAM");
	setting("reload", 1);
	status(0);
	check(value("ram_ready") == 1, "verified RAM must be reloaded after reset");
}

static void wait_audio(int active, int go, int error)
{
	uint64_t deadline = milliseconds() + 1000;

	do {
		status(0);
		if (value("audio") == active && value("go") == go && value("error") == error)
			return;
		check(milliseconds() < deadline, "bounded haptic command completion");
		usleep(1000);
	} while (1);
}

static void device_node(void)
{
	char path[320], name[64], numbers[32];
	struct dirent *entry;
	unsigned int major_id, minor_id;
	DIR *directory = opendir("/sys/class/input");
	int found = 0;

	check(directory != NULL, "input sysfs");
	while ((entry = readdir(directory))) {
		if (strncmp(entry->d_name, "event", 5))
			continue;
		snprintf(path, sizeof(path), "/sys/class/input/%s/device/name", entry->d_name);
		text(path, name, sizeof(name));
		if (strcmp(name, "fshaptic\n"))
			continue;
		snprintf(path, sizeof(path), "/sys/class/input/%s/dev", entry->d_name);
		text(path, numbers, sizeof(numbers));
		check(sscanf(numbers, "%u:%u", &major_id, &minor_id) == 2, "evdev dev_t");
		check(!mknod("/dev/fs3001-ff-test", S_IFCHR | 0600, makedev(major_id, minor_id)), "evdev node");
		found++;
	}
	check(!closedir(directory), "close input sysfs");
	check(found == 1, "exactly one fixture evdev");
}

int main(void)
{
	static const unsigned int faults[] = {
		FS3001_FTUNECFG, FS3001_VCOMPCTRL, FS3001_WFSCFG1, FS3001_WFSCFG2,
		FS3001_WFSLOOP1, FS3001_SYSCTRL, FS3001_INTSTAT1, FS3001_INTMASK1,
		FS3001_ACCKEY, FS3001_ANACTRL, FS3001_OPCTRL,
	};
	struct ff_effect a, b, p, invalid, extra;
	int16_t data[3] = { 1, -1, -1 };
	int16_t *readonly;
	char model[64];
	long starts, generation, owned;
	uint64_t before;
	int fd, other, stream, effects;

	text("/proc/device-tree/model", model, sizeof(model));
	check(!strcmp(model, "linux,dummy-virt"), "dummy machine guard");
	text(PARAMS "ff_tests", model, sizeof(model));
	check(model[0] == 'Y', "RAM FF fixture guard");
	device_node();
	fd = open("/dev/fs3001-ff-test", O_RDWR | O_CLOEXEC);
	other = open("/dev/fs3001-ff-test", O_RDWR | O_CLOEXEC);
	check(fd >= 0 && other >= 0, "two evdev owners");
	check(!ioctl(fd, EVIOCGEFFECTS, &effects) && effects >= 3, "multiple effect slots");
	a = constant(20000);
	b = constant(18000);
	check(!ioctl(fd, EVIOCSFF, &a), "upload constant A");
	check(!ioctl(fd, EVIOCSFF, &b) && a.id != b.id, "upload independent B");
	control_tests(fd, b.id);
	event(fd, a.id, 1);
	status(1);
	check(value("active") == a.id && value("duration") == 20000 && value("go") == 1 &&
	      value("timer") == 1 && value("wake") == 1 && value("error") == 0, "play A snapshot");
	event(fd, b.id, 1);
	status(1);
	starts = value("starts");
	generation = value("generation");
	event(fd, a.id, 0);
	a.replay.length = 5000;
	check(!ioctl(fd, EVIOCSFF, &a), "update inactive A");
	status(1);
	check(value("active") == b.id && value("duration") == 18000 &&
	      value("starts") == starts && value("generation") == generation, "A cannot alter active B");
	check(ioctl(other, EVIOCRMFF, a.id) < 0 && errno == EACCES, "wrong file cannot erase A");
	check(!ioctl(fd, EVIOCRMFF, a.id), "erase inactive A");
	status(1);
	check(value("active") == b.id && value("starts") == starts, "erasing A does not stop B");

	p = periodic(data);
	check(!ioctl(fd, EVIOCSFF, &p) && p.id == a.id && data[1] == 0 && data[2] == 20,
	      "periodic stock timing ABI and slot reuse");
	status(1);
	owned = value("owned");
	invalid = periodic((int16_t *)(uintptr_t)1);
	check(ioctl(fd, EVIOCSFF, &invalid) < 0 && errno == EFAULT, "custom copy-in fault");
	invalid = periodic(data);
	invalid.u.periodic.custom_len = 2;
	check(ioctl(fd, EVIOCSFF, &invalid) < 0 && errno == EINVAL, "short custom array");
	invalid = constant(20);
	invalid.replay.delay = 1;
	check(ioctl(fd, EVIOCSFF, &invalid) < 0 && errno == EOPNOTSUPP, "unsupported delay is not false success");
	for (int waveform = -1; waveform <= 4; waveform++) {
		if (waveform >= 0 && waveform < 3)
			continue;
		data[0] = waveform;
		invalid = periodic(data);
		check(ioctl(fd, EVIOCSFF, &invalid) < 0 && errno == EINVAL, "RTP table bounds");
	}
	readonly = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
	check(readonly != MAP_FAILED, "copy-out fault mapping");
	readonly[0] = 2;
	check(!mprotect(readonly, 4096, PROT_READ), "read-only custom data");
	invalid = periodic(readonly);
	invalid.id = p.id;
	check(ioctl(fd, EVIOCSFF, &invalid) < 0 && errno == EFAULT, "copy-out fault preserves old periodic slot");
	check(!munmap(readonly, 4096), "unmap copy-out fixture");
	status(1);
	check(value("owned") == owned && value("valid") == owned && value("active") == b.id &&
	      value("starts") == starts, "failed upload is transactional");
	event(fd, p.id, 1);
	status(1);
	check(value("waveform") == 1 && value("captured") == 64 && value("mismatches") == 0 &&
	      value("rtp_error") == 0 && value("state") == 0 && value("wake") == 0 &&
	      value("qos") == 0 && value("go") == 0, "real request_firmware and exact RTP I2C");
	starts = value("starts");
	usleep(100000);
	status(1);
	check(value("starts") == starts, "no duplicate worker replay");

	setting("rtp_fault", 14);
	event(fd, p.id, 1);
	waiting();
	before = milliseconds();
	extra = constant(12000);
	check(!ioctl(other, EVIOCSFF, &extra), "upload while RTP owns hardware");
	check(milliseconds() - before < 400, "upload does not sleep behind FIFO transfer");
	generation = value("generation");
	event(fd, b.id, 0);
	status(0);
	check(value("active") == p.id && value("generation") == generation, "unrelated stop cannot cancel RTP");
	event(fd, p.id, 0);
	status(1);
	check(value("rtp_error") == -ECANCELED && value("go") == 0 && value("wake") == 0 &&
	      value("qos") == 0, "atomic stop cancels in-flight RTP");
	event(fd, p.id, 1);
	waiting();
	event(fd, b.id, 1);
	status(1);
	check(value("active") == b.id && value("mode") == 3 && value("go") == 1 &&
	      value("error") == 0, "RTP to RAM ownership handover");
	setting("rtp_fault", 0);
	event(fd, p.id, 0);
	status(1);
	check(value("active") == b.id && value("go") == 1, "stale RTP stop cannot stop RAM");

	b.replay.length = 60;
	check(!ioctl(fd, EVIOCSFF, &b), "update active B");
	status(1);
	check(value("duration") == 60 && value("active") == b.id && value("timer") == 1, "active upload applied");
	b.replay.length = 350;
	check(!ioctl(fd, EVIOCSFF, &b), "replace old timer generation");
	status(1);
	usleep(100000);
	status(1);
	check(value("active") == b.id && value("go") == 1 && value("duration") == 350,
	      "old timer cannot stop newer generation");
	usleep(350000);
	status(1);
	check(value("state") == 0 && value("go") == 0 && value("timer") == 0 &&
	      value("wake") == 0 && value("active") == -1, "timer stops and releases wake ownership");

	for (unsigned int i = 0; i < sizeof(faults) / sizeof(*faults); i++) {
		setting("fail_register", faults[i]);
		event(fd, b.id, 1);
		status(1);
		check(value("error") == -EREMOTEIO && value("state") == 0 && value("timer") == 0 &&
		      value("wake") == 0, "RAM programming fault is retained and unwound");
		setting("fail_register", -1);
		setting("reload", 1);
	}
	b.replay.length = 20000;
	check(!ioctl(fd, EVIOCSFF, &b), "restore B");
	event(fd, b.id, 1);
	status(1);
	check(!close(fd), "evdev close flushes its effects");
	status(1);
	check(value("go") == 0 && value("wake") == 0 && value("owned") == 1 &&
	      value("valid") == 1, "close stopped B and freed both file-owned slots");
	{
		static const char * const malformed[] = {
			"1", "0 1 0 0 0", "0 1 0 0 0 0 extra", "32 1 0 0 0 0",
			"0 256 0 0 0 0", "0 2 0 0 0 0", "0 1 9 0 0 0",
			"0 1 1 128 0 0", "0 1 1 1 16 0", "0 1 1 1 0 256", "-1 1 0 0 0 0",
			"4294967296 1 0 0 0 0", "18446744073709551616 1 0 0 0 0",
			"0 4294967297 0 0 0 0", "0 1 4294967296 0 0 0",
		};

		for (unsigned int i = 0; i < sizeof(malformed) / sizeof(*malformed); i++)
			audio_request(malformed[i], EINVAL);
	}
	/* The old play=0 path unlocked a mutex it never acquired. A valid NOP
	 * now has balanced ownership, and a zero-play stop always drains it.
	 */
	audio_request("0 1 0 0 0 0", 0);
	wait_audio(1, 0, 0);
	audio_request("0 255 0 0 0 0", 0);
	wait_audio(0, 0, 0);
	check(!value("audio_timer") && !value("wake"), "zero-play stop releases command producer");
	audio_request("1 1 1 1 0 128", 0);
	wait_audio(1, 1, 0);
	event(other, extra.id, 1);
	status(1);
	check(value("audio") == 1 && value("active") == -1 && value("go") == 1,
	      "atomic FF event cannot preempt haptic command owner");
	check(ioctl(other, EVIOCSFF, &extra) < 0 && errno == EBUSY, "upload excluded from haptic command ownership");
	audio_request("2 1 8 0 0 96", 0);
	before = milliseconds();
	do {
		status(0);
		if (value("gain") == 96)
			break;
		check(milliseconds() - before < 1000, "queued haptic gain programming");
		usleep(1000);
	} while (1);
	audio_request("3 1 2 0 0 0", 0);
	wait_audio(1, 0, 0);
	audio_request("0 255 0 0 0 0", 0);
	wait_audio(0, 0, 0);
	check(!value("audio_timer") && !value("wake"), "command stop drains timer/work/wakeup");
	event(other, extra.id, 1);
	status(1);
	audio_request("0 255 0 0 0 0", 0);
	status(1);
	check(value("active") == extra.id && value("go") == 1 && value("wake") == 1,
	      "inactive audio stop does not stop another FF producer");
	event(other, extra.id, 0);
	status(1);
	setting("fail_register", FS3001_WFSCFG1);
	audio_request("4 1 1 1 0 128", 0);
	wait_audio(0, 0, -EREMOTEIO);
	check(!value("audio_timer") && !value("wake"), "asynchronous command fault unwinds owner");
	setting("fail_register", -1);
	setting("reload", 1);
	audio_request("5 1 1 1 0 128", 0);
	wait_audio(1, 1, 0);

	/* A close during a different producer's session must still free FF slots. */
	stream = open("/proc/tiktap_buf", O_RDWR | O_CLOEXEC);
	check(stream >= 0, "stream producer");
	check(write(stream, "x", 1) == 1, "stream claims hardware");
	status(0);
	check(!value("audio") && !value("audio_timer") && !value("wake"),
	      "stream drains active haptic command owner before publication");
	check(!close(other), "close FF owner during stream");
	status(0);
	check(value("owned") == 0 && value("valid") == 0, "stream cannot retain a dead FF file owner");
	check(write(stream, "xx", 2) == 2, "stream stop");
	check(!close(stream), "close stream producer");
	fd = open("/dev/fs3001-ff-test", O_RDWR | O_CLOEXEC);
	check(fd >= 0, "reopen evdev");
	a = constant(20000);
	check(!ioctl(fd, EVIOCSFF, &a) && a.id == 0, "all closed owners' slots reusable");
	event(fd, a.id, 1);
	status(1);
	check(value("go") == 1, "play before detach");
	event(fd, a.id, 0);
	status(1);
	audio_request("6 1 1 1 0 128", 0);
	wait_audio(1, 1, 0);
	setting("detach", 1);
	check(ioctl(fd, EVIOCSFF, &a) < 0 && errno == ENODEV, "old evdev refuses upload after removal");
	check(!close(fd), "close removed input device");
	check(!unlink("/dev/fs3001-ff-test"), "remove disposable node");
	printf("FS3001-FF io-cases=%u result=0\n", cases);
	return 0;
}
