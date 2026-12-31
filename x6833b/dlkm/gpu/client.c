// SPDX-License-Identifier: GPL-2.0-only
/* Userspace JM contracts on the diskless virt G57 model, ARM and AArch64. */
#include <nolibc.h>
#define MALI_USE_CSF 0
#define IS_ENABLED(x) 0
#include "../../../vendor/mediatek/kernel_modules/gpu/gpu_mali/mali_avalon/a16w_jm/drivers/gpu/arm/midgard/include/uapi/gpu/arm/midgard/mali_kbase_ioctl.h"

#define CHECK(expr) do { \
	if (!(expr)) { \
		printf("JM_FAIL:%d errno=%d\n", __LINE__, errno); \
		return 1; \
	} \
} while (0)

/* The first 48 bytes are common to both v2 encodings, v3 prepends seq_nr. */
struct atom {
	uint64_t jc, cookie[2], extres;
	uint16_t count;
	uint8_t jit[2], dep[4], id, prio, device, slot;
	uint32_t request;
};

struct event {
	uint32_t code;
	uint8_t id, pad[3];
	uint64_t cookie[2];
};

_Static_assert(sizeof(struct atom) == 48 && sizeof(struct event) == 24, "JM layout");
_Static_assert(KBASE_IOCTL_JOB_SUBMIT == 0x40108002, "stock submit");

static int properties(int fd)
{
	uint8_t buf[4096];
	unsigned int found = 0;
	struct kbase_ioctl_get_gpuprops p = { 0 };
	int bytes = ioctl(fd, KBASE_IOCTL_GET_GPUPROPS, &p);

	CHECK(bytes > 0 && bytes < sizeof(buf));
	memset(buf, 0xca, sizeof(buf));
	p.buffer = (uintptr_t)buf;
	p.size = bytes - 1;
	CHECK(ioctl(fd, KBASE_IOCTL_GET_GPUPROPS, &p) == -1 && errno == EINVAL && buf[0] == 0xca);
	p.size = bytes;
	CHECK(ioctl(fd, KBASE_IOCTL_GET_GPUPROPS, &p) == bytes && buf[bytes] == 0xca);
	for (int off = 0; off < bytes;) {
		uint32_t id;
		uint64_t value = 0;
		int len;

		CHECK(off + 4 <= bytes);
		memcpy(&id, buf + off, 4);
		off += 4;
		len = 1 << (id & 3);
		CHECK(off + len <= bytes);
		memcpy(&value, buf + off, len);
		off += len;
		switch (id >> 2) {
		case KBASE_GPUPROP_RAW_GPU_ID:
			CHECK(value == 0x90930010);
			found |= 1;
			break;
		case KBASE_GPUPROP_RAW_SHADER_PRESENT:
			CHECK(value != 0);
			found |= 2;
			break;
		case KBASE_GPUPROP_MINOR_REVISION:
			CHECK(value == 1);
			found |= 4;
			break;
		}
	}
	CHECK(found == 7);
	return 0;
}

static int jobs(int fd, int stride, uintptr_t chain)
{
	/* Each array ends at a page boundary. Only the dummy model may receive
	 * the fragment requests; it models JS0 and IRQs without reading the chain.
	 */
	uint8_t *area = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	struct kbase_ioctl_job_submit submit = { .nr_atoms = 2, .stride = stride };
	struct pollfd p = { .fd = fd, .events = POLLIN };
	struct event ev;
	uint8_t *start;

	CHECK(area != MAP_FAILED && munmap(area + 4096, 4096) == 0);
	start = area + 4096 - 2 * stride;
	submit.addr = (uintptr_t)start;
	if (stride != 64 && stride != 72) {
		CHECK(ioctl(fd, KBASE_IOCTL_JOB_SUBMIT, &submit) == -1 && errno == EINVAL);
		CHECK(poll(&p, 1, 0) == 0 && munmap(area, 4096) == 0);
		return 0;
	}
	for (int i = 0; i < 2; i++) {
		int seq = stride == 72;
		uint64_t *data = (uint64_t *)(start + i * stride);
		struct atom *a = (struct atom *)(data + seq);

		if (seq)
			*data = 123 + i;
		a->id = 25 + i;
		a->cookie[0] = 0x1122334455667788ULL + stride;
		a->cookie[1] = 0x8877665544332211ULL + i;
		if (chain) {
			a->request = 1; /* BASE_JD_REQ_FS */
			a->jc = chain + 64 * i;
		}
		if (i) {
			a->dep[0] = 25;
			a->dep[1] = 1;
		}
	}
	CHECK(ioctl(fd, KBASE_IOCTL_JOB_SUBMIT, &submit) == 0);
	for (int i = 0; i < 2; i++) {
		CHECK(poll(&p, 1, 5000) == 1 && (p.revents & POLLIN));
		CHECK(read(fd, &ev, sizeof(ev)) == sizeof(ev));
		CHECK(ev.code == 1 && ev.id == 25 + i && ev.cookie[0] == 0x1122334455667788ULL + stride &&
		      ev.cookie[1] == 0x8877665544332211ULL + i);
	}
	CHECK(poll(&p, 1, 0) == 0 && munmap(area, 4096) == 0);
	return 0;
}

static int session(int minor)
{
	struct kbase_ioctl_version_check version = { .major = 11, .minor = minor };
	struct kbase_ioctl_set_flags flags = { 0 };
	struct kbase_ioctl_get_context_id context = { .id = ~0U };
	struct kbase_ioctl_get_ddk_version ddk = { 0 };
	union kbase_ioctl_mem_alloc alloc = { .in = { 2, 2, 0, 15 | (1 << 13) } };
	char release[96];
	int n, fd = open("/dev/mali0", O_RDWR | O_CLOEXEC);
	void *tracking;
	volatile uint32_t *mem;

	CHECK(fd >= 0 && ioctl(fd, KBASE_IOCTL_VERSION_CHECK, &version) == 0);
	CHECK(version.major == 11 && version.minor == minor);
	CHECK(properties(fd) == 0);
	CHECK(ioctl(fd, KBASE_IOCTL_SET_FLAGS, &flags) == 0);
	CHECK(ioctl(fd, KBASE_IOCTL_GET_CONTEXT_ID, &context) == 0 && context.id != ~0U);
	n = ioctl(fd, KBASE_IOCTL_GET_DDK_VERSION, &ddk);
	CHECK(n > 1 && n < sizeof(release));
	ddk.version_buffer = (uintptr_t)release;
	ddk.size = n;
	CHECK(ioctl(fd, KBASE_IOCTL_GET_DDK_VERSION, &ddk) == n && !release[n - 1]);
	CHECK(!strcmp(release, "K:r54p1-12eac0(GPL)"));
	tracking = mmap(NULL, 4096, PROT_NONE, MAP_SHARED, fd, 3 * 4096);
	CHECK(tracking != MAP_FAILED);
	CHECK(ioctl(fd, KBASE_IOCTL_MEM_ALLOC, &alloc) == 0);
	CHECK((alloc.out.flags & (1 << 13)) && alloc.out.gpu_va && alloc.out.gpu_va < 0x80000000ULL);
	mem = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, alloc.out.gpu_va);
	CHECK(mem != MAP_FAILED);
	mem[0] = 0x12345678;
	mem[2047] = 0x87654321;
	for (int query = 1; query <= 2; query++) {
		union kbase_ioctl_mem_query q = { .in = { (uintptr_t)mem, query } };

		CHECK(ioctl(fd, KBASE_IOCTL_MEM_QUERY, &q) == 0 && q.out.value == 2);
	}
	CHECK(mem[0] == 0x12345678 && mem[2047] == 0x87654321);
	mem[0] = 0;
	CHECK(!jobs(fd, 64, 0) && !jobs(fd, 72, 0));
	CHECK(!jobs(fd, 72, (uintptr_t)mem));
	CHECK(!jobs(fd, 48, 0) && !jobs(fd, 56, 0));
	CHECK(!jobs(fd, 52, 0) && !jobs(fd, 80, 0));
	CHECK(munmap((void *)mem, 8192) == 0);
	CHECK(munmap(tracking, 4096) == 0 && close(fd) == 0);
	printf("JM_PASS:%d UK=11.%d G57r0p1 ctx=%u JS0=2\n",
	       (int)sizeof(void *) * 8, minor, context.id);
	return 0;
}

int main(int argc, char **argv)
{
	int probe = open("/proc/device-tree/x6833b,sspm-ram", O_RDONLY);

	CHECK(argc == 1 && probe >= 0 && close(probe) == 0);
	probe = open("/sys/module/virt_gpu_mem/parameters/valid", O_RDONLY);
	CHECK(probe >= 0 && close(probe) == 0);
	CHECK(!session(38));
	CHECK(!session(46));
	return 0;
}
