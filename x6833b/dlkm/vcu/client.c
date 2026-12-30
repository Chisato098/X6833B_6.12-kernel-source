// SPDX-License-Identifier: GPL-2.0-only
/* Build twice with Linux nolibc, for AArch32 and AArch64 userspace. */
#include <nolibc.h>

#define CHECK(expr) do { \
	if (!(expr)) { \
		printf("VCU_FAIL:%d errno=%d\n", __LINE__, errno); \
		return 1; \
	} \
} while (0)

struct message {
	int32_t id;
	uint32_t len;
	uint8_t payload[80];
	uint8_t guard[8];
};

static int signal_vcu(int fd, unsigned int cmd, unsigned int value)
{
	struct message init = { .id = 0, .len = 28, .payload = {value} };

	return ioctl(fd, cmd, &init);
}

static int produce(int fd, unsigned int set, int id)
{
	for (int j = 0; j < 2; j++) {
		char value = '0' + id + 3 * j;
		int param = open("/sys/module/vcu_peer/parameters/send", O_WRONLY);

		CHECK(param >= 0);
		CHECK(write(param, &value, 1) == 1);
		CHECK(close(param) == 0);
	}
	/* The second send returns once the receiver requests its next IPI. */
	CHECK(signal_vcu(fd, set, 0) == 0);
	return 0;
}

static int exchange(unsigned int capacity, int id)
{
	const unsigned int get = capacity == 80 ? 0xc058760a : 0xc048760a;
	const unsigned int set = capacity == 80 ? 0x40587600 : 0x40487600;
	int fd = open("/dev/vcu-test", O_RDWR), status;
	pid_t pid;
	struct message m;
	unsigned char *raw = (unsigned char *)&m;

	CHECK(fd >= 0);
	/* The receiver must refuse invalid lengths/IDs before touching a queue. */
	memset(&m, 0, sizeof(m));
	m.id = id;
	m.len = capacity + 1;
	CHECK(ioctl(fd, set, &m) == -1 && errno == EINVAL);
	m.len = 0;
	for (int invalid = -1; invalid <= 20; invalid += 21) {
		m.id = invalid;
		CHECK(ioctl(fd, set, &m) == -1 && errno == EINVAL);
		CHECK(ioctl(fd, get, &m) == -1 && errno == EINVAL);
	}
	CHECK(signal_vcu(fd, set, 1) == 0);
	pid = fork();
	CHECK(pid >= 0);
	if (!pid)
		exit(produce(fd, set, id));
	for (int round = 0; round < 2; round++) {
		unsigned int len = round ? 7 : 64;

		memset(&m, 0xa5, sizeof(m));
		m.id = id;
		CHECK(ioctl(fd, get, &m) == 0);
		CHECK(m.id == id && m.len == len);
		for (unsigned int i = 0; i < capacity; i++)
			CHECK(m.payload[i] == (i < len ? 16 * id + i : 0));
		for (unsigned int i = capacity + 8; i < sizeof(m); i++)
			CHECK(raw[i] == 0xa5);
		m.len = capacity;
		for (unsigned int i = 0; i < capacity; i++)
			m.payload[i] = 0xc3 ^ i;
		CHECK(ioctl(fd, set, &m) == 0);
		CHECK(m.payload[capacity - 1] == 0x39);
		for (unsigned int i = capacity + 8; i < sizeof(m); i++)
			CHECK(raw[i] == 0xa5);
	}
	/* The real daemon shutdown path wakes each of the three queues once. */
	for (int i = 0; i < 3; i++) {
		memset(&m, 0xa5, sizeof(m));
		m.id = (id - 1 + i) % 3 + 1;
		CHECK(ioctl(fd, get, &m) == 0);
		for (unsigned int k = 0; k < sizeof(m); k++)
			CHECK(raw[k] == (k < capacity + 8 ? 0 : 0xa5));
	}
	CHECK(waitpid(pid, &status, 0) == pid && status == 0);
	CHECK(close(fd) == 0);
	printf("VCU_PASS:bits=%d bytes=%d id=%d\n", (int)sizeof(void *) * 8, capacity + 8, id);
	return 0;
}

int main(void)
{
	for (int id = 1; id <= 3; id++) {
		CHECK(exchange(80, id) == 0);
		CHECK(exchange(64, id) == 0);
	}
	return 0;
}
