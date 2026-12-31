// SPDX-License-Identifier: GPL-2.0-only
/* Independent wire layouts. Never include the producer's message headers. */
#include <nolibc.h>

#define BITS ((int)sizeof(void *) * 8)
/* Exercise an actual short commit inside the 512 KiB allocation. */
#define SIZE (get == 0xc058760aU ? 0x40000U : 0x80000U)
#define BASE ((uint8_t *)0x50000000UL)
#define CHECK(expr) do { if (!(expr)) { \
	printf("CODEC_FAIL:line=%d errno=%d\n", __LINE__, errno); return 1; } } while (0)

struct message {
	int32_t channel;
	uint32_t len;
	uint32_t words[20];
	uint32_t guard;
};

static unsigned int get, set;

static int signal_vcu(int fd, unsigned int on)
{
	struct message obj = { .len = 28, .words = {on} };

	return ioctl(fd, set, &obj);
}

static int send_query(int enc, unsigned int id, int expect)
{
	int file = open(enc ? "/sys/module/mtk_vcodec_enc/parameters/query" :
			      "/sys/module/mtk_vcodec_dec/parameters/query", O_WRONLY);
	char op = '0' + id;
	int n;

	CHECK(file >= 0);
	n = write(file, &op, 1);
	CHECK(expect ? n == -1 && errno == expect : n == 1);
	CHECK(!close(file));
	return 0;
}

static int open_vcu(void)
{
	int fd;
	uint8_t *mem;

	if (prctl(PR_SET_NAME, (unsigned long)"v3avpud", 0, 0, 0))
		return -1;
	fd = open("/dev/vcu-test", O_RDWR);
	if (fd < 0)
		return -1;
#ifdef __NR_mmap2
	/* The 32-bit off_t wrapper would sign-extend the commit selector. */
	mem = (void *)my_syscall6(__NR_mmap2, BASE, SIZE, PROT_READ | PROT_WRITE,
				 MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0x88000U);
#else
	mem = mmap(BASE, SIZE, PROT_READ | PROT_WRITE,
		   MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0x88000000U);
#endif
	if (mem != BASE || signal_vcu(fd, 1))
		return -1;
	return fd;
}

static int receive(int fd, struct message *m, int channel)
{
	memset(m, 0xa5, sizeof(*m));
	m->channel = channel;
	CHECK(!ioctl(fd, get, m));
	CHECK(m->guard == 0xa5a5a5a5);
	return 0;
}

static int request(int fd, int enc, int sizes, int legacy)
{
	unsigned int channel = enc ? 3 : 1, ctx = 13 + enc;
	struct message expected = { .channel = channel };
	struct message m;

	if (legacy && enc) {
		expected.len = 24;
		expected.words[0] = 0x1004;
		expected.words[1] = sizes;
		expected.words[2] = ctx;
	} else if (legacy) {
		expected.len = 32;
		expected.words[0] = 0xa006;
		expected.words[1] = ctx;
		expected.words[2] = 8 + sizes;
		expected.words[4] = ctx;
	} else {
		expected.len = 40;
		expected.words[0] = enc ? 0x1100 : 0xa100;
		expected.words[1] = expected.words[2] = ctx;
		expected.words[8] = sizes;
	}
	CHECK(!receive(fd, &m, channel));
	CHECK(!memcmp(&m, &expected, get == 0xc058760aU ? 88 : 72));
	return 0;
}

static struct message reply(int enc, int sizes, int legacy)
{
	unsigned int ctx = 13 + enc, count = enc ? 64 : 128;
	unsigned int stride = (sizes ? 9 : 3) + !legacy;
	uint32_t *base = (uint32_t *)(BASE + SIZE) - stride * count;
	struct message m = { .channel = enc ? 3 : 1 };

	for (int i = 0; i < count; i++) {
		uint32_t *row = base + stride * i;

		row[0] = (!sizes && i % 2) ? 0x32314d4e : 0x34363248;
		row[1] = sizes ? 7 + i : (i % 2 ? 2 : enc);
		row[2] = sizes ? 31 + i : (i % 2 ? 2 : 1);
		if (!legacy)
			row[3] = 0;
		if (sizes) {
			uint32_t step[] = { 64, 2048 + 16 * i, 16, 64, 1088 + 16 * i, 16 };

			memcpy(row + stride - 6, step, sizeof(step));
		}
	}
	if (legacy && enc) {
		m.len = 40;
		m.words[0] = 0x2004;
		m.words[2] = ctx;
		m.words[4] = sizes;
		m.words[8] = (uintptr_t)base;
	} else if (legacy) {
		m.len = 48;
		m.words[0] = 0xb006;
		/* V753 zeroes the context word and echoes the cookie. */
		m.words[4] = ctx;
		m.words[6] = 8 + sizes;
		m.words[10] = (uintptr_t)base;
	} else {
		m.len = 48;
		m.words[0] = enc ? 0x2100 : 0xb100;
		m.words[1] = m.words[2] = ctx;
		m.words[8] = (uintptr_t)base;
		m.words[10] = sizes;
	}
	return m;
}

static const int rejected[] = { EMSGSIZE, EMSGSIZE, EPROTO, EIO, ERANGE, ERANGE,
				ERANGE, ERANGE, ERANGE };

static int malformed(int fd, int enc)
{
	for (int i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
		struct message m;
		uint32_t *addr;

		CHECK(!request(fd, enc, i % 2, 1));
		m = reply(enc, i % 2, 1);
		addr = &m.words[enc ? 8 : 10];
		switch (i) {
		case 0: m.len--; break;
		case 1: m.len++; break;
		case 2: m.words[enc ? 4 : 6] ^= 1; break;
		case 3: m.words[enc ? 1 : 2] = ~0U; break;
		case 4: *addr = 0; break;
		case 5: *addr = (uintptr_t)BASE - 4; break;
		case 6: *addr += 4; break; /* last word crosses the mapping */
		case 7: *addr = (uintptr_t)BASE + 1; break;
		case 8: *addr = 0xfffffffcU; break;
		}
		CHECK(!ioctl(fd, set, &m));
	}
	return 0;
}

static int exchange(int enc, int legacy, int check_stale)
{
	int fd = open_vcu(), status;
	struct message m;
	pid_t pid;

	CHECK(fd >= 0);
	pid = fork();
	CHECK(pid >= 0);
	if (!pid) {
		if (check_stale)
			CHECK(!send_query(enc, legacy ? 6 : 7, EAGAIN));
		if (legacy) {
			CHECK(!send_query(enc, 5, 0));
			CHECK(!send_query(enc, 2, enc ? 0 : EOPNOTSUPP));
			for (int i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++)
				CHECK(!send_query(enc, i % 2, rejected[i]));
		}
		for (int i = 0; i < 2; i++)
			CHECK(!send_query(enc, i, 0));
		CHECK(!signal_vcu(fd, 0));
		exit(0);
	}
	if (legacy)
		CHECK(!malformed(fd, enc));
	for (int i = 0; i < 2; i++) {
		CHECK(!request(fd, enc, i, legacy));
		m = reply(enc, i, legacy);
		if (legacy) {
			/* A different cookie cannot consume the waiter or change
			 * its table. Test both halves of the 64-bit wire field.
			 */
			struct message wrong = m;

			wrong.words[(enc ? 2 : 4) + i] ^= 1;
			wrong.words[enc ? 4 : 6] = 99;
			CHECK(!ioctl(fd, set, &wrong));
			if (!enc) {
				wrong = m;
				wrong.words[1] = 15;
				wrong.words[6] = 99;
				CHECK(!ioctl(fd, set, &wrong));
			}
		}
		CHECK(!ioctl(fd, set, &m));
	}
	for (int i = 0; i < 3; i++) {
		CHECK(!receive(fd, &m, (i + 2 * enc) % 3 + 1));
		CHECK(!m.channel && !m.len);
	}
	CHECK(waitpid(pid, &status, 0) == pid && !status);
	CHECK(!munmap(BASE, SIZE) && !close(fd));
	if (legacy)
		printf("CODEC_RECOVERY:bits=%d enc=%d malformed=9 contexts=%d extra=1\n",
		       BITS, enc, enc ? 2 : 4);
	printf("CODEC_PASS:bits=%d legacy=%d enc=%d formats=%d sizes=%d\n",
	       BITS, legacy, enc, enc ? 64 : 128, enc ? 64 : 128);
	return 0;
}

/* BSP control: the 5.10 service has no handler for 0xa100. Its next GET
 * blocks until the real transport times out and terminates the registered
 * service. The producer has no reference to either the service fd or VMA.
 */
static int control(int stale)
{
	int ready[2], status;
	char marker;
	pid_t peer;

	CHECK(!pipe(ready));
	peer = fork();
	CHECK(peer >= 0);
	if (!peer) {
		struct message m;
		uint64_t term = 1U << (SIGTERM - 1);
		int fd = open_vcu();

		/* The transport sends TERM followed by KILL. Queue the first
		 * signal so the result is independent of vCPU scheduling.
		 */
		CHECK(!my_syscall4(__NR_rt_sigprocmask, 0, &term, NULL, sizeof(term)));
		CHECK(fd >= 0 && write(ready[1], "1", 1) == 1);
		CHECK(!request(fd, 0, 0, 0));
		CHECK(write(ready[1], "2", 1) == 1);
		receive(fd, &m, 1);
		exit(1);
	}
	CHECK(!close(ready[1]));
	CHECK(read(ready[0], &marker, 1) == 1 && marker == '1');
	CHECK(!send_query(0, stale ? 6 : 0, stale ? EIO : EBADMSG));
	CHECK(read(ready[0], &marker, 1) == 1 && marker == '2');
	CHECK(!close(ready[0]));
	CHECK(waitpid(peer, &status, 0) == peer);
	CHECK(status == SIGKILL);
	printf("CODEC_%s:bits=%d msg=A100 timeout=1 signal=9\n", stale ? "STALE" : "CONTROL", BITS);
	return 0;
}

int main(int argc, char **argv)
{
	int check_stale = argc > 1 && !strcmp(argv[1], "legacy");

	get = 0xc058760aU;
	set = 0x40587600U;
	if (argc > 1 && !strcmp(argv[1], "stale")) {
		CHECK(!control(1));
	} else if (argc > 1 && !strcmp(argv[1], "control")) {
		CHECK(!control(0));
	} else {
		CHECK(!exchange(0, 1, check_stale));
		CHECK(!exchange(1, 1, check_stale));
	}
	get = 0xc048760aU;
	set = 0x40487600U;
	CHECK(!exchange(0, 0, check_stale));
	CHECK(!exchange(1, 0, check_stale));
	return 0;
}
