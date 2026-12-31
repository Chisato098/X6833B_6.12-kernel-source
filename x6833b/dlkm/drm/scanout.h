/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless G57 + RAM OVL client. The dummy GPU completes fragment jobs
 * without fetching the chain. The OVL records the addresses without DMA.
 */
#ifndef X6833B_SCANOUT_H
#define X6833B_SCANOUT_H

#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/sync_file.h>
#include "../gpu/jm_abi.h"

struct shared_fb {
	int dma;
	uint32_t fb, handle;
	void *gpu_va;
};

struct scanout {
	int gpu, stream;
	uint32_t context;
	void *tracking, *chain;
	struct shared_fb pair[2][2];
};

struct jm_job {
	uint64_t seq;
	struct atom a;
	uint64_t reserved[2];
};

struct jm_fence {
	int fd, stream;
};

_Static_assert(sizeof(struct jm_job) == 72 && sizeof(struct jm_fence) == 8, "stock atom ABI");
_Static_assert(KBASE_IOCTL_MEM_IMPORT == 0xc0188016U, "JM dma-buf import");

#ifndef GR_HWC
static void check_pixels(int dma, int tag, int write)
{
	struct dma_buf_sync sync = { .flags = write ? DMA_BUF_SYNC_WRITE : DMA_BUF_SYNC_READ };
	volatile uint32_t *pixels = mmap(NULL, buffer.size, PROT_READ | PROT_WRITE, MAP_SHARED, dma, 0);
	uint32_t last = (HEIGHT - 1) * (buffer.pitch / 4) + WIDTH - 1;

	CHECK(pixels != MAP_FAILED && !ioctl(dma, DMA_BUF_IOCTL_SYNC, &sync));
	if (write) {
		pixels[0] = 0xff402000U + tag;
		pixels[last] = 0xff008000U + tag;
	} else {
		CHECK(pixels[0] == 0xff402000U + tag && pixels[last] == 0xff008000U + tag);
	}
	sync.flags |= DMA_BUF_SYNC_END;
	CHECK(!ioctl(dma, DMA_BUF_IOCTL_SYNC, &sync));
	CHECK(!munmap((void *)pixels, buffer.size));
}

static void attach_fb(struct scanout *s, int i, const char *name)
{
	struct shared_fb *b = &s->pair[i / 2][i % 2];
	struct dma_heap_allocation_data alloc = { .len = buffer.size, .fd_flags = O_RDWR | O_CLOEXEC };
	union kbase_ioctl_mem_import imp = { .in = {
		.flags = (1 << 2) | (1 << 3) | (1 << 18), /* GPU RD/WR, IMPORT_SHARED */
		.phandle = PTR(&b->dma), .type = 2, /* BASE_MEM_IMPORT_TYPE_UMM */
	} };
	struct drm_prime_handle prime = {};
	struct statx original, exported;
	union kbase_ioctl_mem_query q = {};
	int heap = open(name, O_RDONLY | O_CLOEXEC);

	CHECK(heap >= 0 && !ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &alloc));
	CHECK(!close(heap));
	b->dma = alloc.fd;
	check_pixels(b->dma, i, 1);
	CHECK(!ioctl(s->gpu, KBASE_IOCTL_MEM_IMPORT, &imp));
	CHECK((imp.out.flags & (1 << 14)) && imp.out.va_pages == buffer.size / 4096);
	b->gpu_va = mmap(NULL, buffer.size, PROT_NONE, MAP_SHARED, s->gpu, imp.out.gpu_va);
	CHECK(b->gpu_va != MAP_FAILED);
	q.in.gpu_addr = PTR(b->gpu_va);
	q.in.query = KBASE_MEM_QUERY_VA_SIZE;
	CHECK(!ioctl(s->gpu, KBASE_IOCTL_MEM_QUERY, &q) && q.out.value == imp.out.va_pages);
	prime.fd = b->dma;
	CHECK(!ioctl(fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &prime) && prime.handle);
	b->handle = prime.handle;
	prime.handle = 0;
	CHECK(!ioctl(fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &prime) && prime.handle == b->handle);
	/* Drop the allocator's descriptor. Subsequent GEM_SUBMIT and CPU reads
	 * must use a re-export of this exact allocation, without copying it.
	 */
	prime.flags = DRM_CLOEXEC | DRM_RDWR;
	prime.fd = -1;
	CHECK(!ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime) && prime.fd >= 0 && prime.fd != b->dma);
	CHECK(!statx(b->dma, "", AT_EMPTY_PATH, STATX_INO | STATX_SIZE, &original));
	CHECK(!statx(prime.fd, "", AT_EMPTY_PATH, STATX_INO | STATX_SIZE, &exported));
	CHECK(original.stx_ino && original.stx_ino == exported.stx_ino &&
	      original.stx_dev_major == exported.stx_dev_major && original.stx_dev_minor == exported.stx_dev_minor &&
	      original.stx_size == buffer.size && exported.stx_size == buffer.size);
	CHECK(!close(b->dma));
	b->dma = prime.fd;
	CHECK(!create_fb_handle(b->handle, i & 1 ? DRM_FORMAT_ABGR8888 : DRM_FORMAT_XBGR8888,
				i & 1 ? PREMULT : 0, &b->fb) && b->fb);
}

#endif

static void jm_start(struct scanout *s)
{
	struct kbase_ioctl_version_check uk = { .major = 11, .minor = 38 };
	struct kbase_ioctl_set_flags flags = {};
	struct kbase_ioctl_get_context_id id = { .id = ~0U };
	struct kbase_ioctl_stream_create stream = { .name = "x6833b-display" };
	union kbase_ioctl_mem_alloc alloc = { .in = { 1, 1, 0, 15 | (1 << 13) } };
	int guard = open("/proc/device-tree/x6833b,sspm-ram", O_RDONLY);

	CHECK(guard >= 0 && !close(guard));
	guard = open("/sys/module/virt_gpu_mem/parameters/valid", O_RDONLY);
	CHECK(guard >= 0 && !close(guard));
	s->gpu = open("/dev/mali0", O_RDWR | O_CLOEXEC);
	CHECK(s->gpu >= 0 && !ioctl(s->gpu, KBASE_IOCTL_VERSION_CHECK, &uk));
	CHECK(uk.major == 11 && uk.minor == 38 && !ioctl(s->gpu, KBASE_IOCTL_SET_FLAGS, &flags));
	CHECK(!ioctl(s->gpu, KBASE_IOCTL_GET_CONTEXT_ID, &id) && id.id != ~0U);
	s->context = id.id;
	s->tracking = mmap(NULL, 4096, PROT_NONE, MAP_SHARED, s->gpu, 3 * 4096);
	CHECK(s->tracking != MAP_FAILED && !ioctl(s->gpu, KBASE_IOCTL_MEM_ALLOC, &alloc));
	s->chain = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, s->gpu, alloc.out.gpu_va);
	CHECK(s->chain != MAP_FAILED);
	memset(s->chain, 0, 4096);
	s->stream = ioctl(s->gpu, KBASE_IOCTL_STREAM_CREATE, &stream);
	CHECK(s->stream >= 0);
}

static void jm_events(int gpu, int first, unsigned int count)
{
	struct pollfd p = { .fd = gpu, .events = POLLIN };
	unsigned int seen = 0;

	for (unsigned int i = 0; i < count; i++) {
		struct event event;

		CHECK(poll(&p, 1, 5000) == 1 && p.revents == POLLIN);
		CHECK(read(gpu, &event, sizeof(event)) == sizeof(event));
		CHECK(event.code == 1 && event.id >= first && event.id < first + count);
		seen |= 1U << (event.id - first);
	}
	CHECK(seen == (1U << count) - 1 && !poll(&p, 1, 0));
}

static void jm_render(struct scanout *s, struct shared_fb *pair, int frame)
{
	uint64_t ext[] = { PTR(pair[0].gpu_va) | 1, PTR(pair[1].gpu_va) | 1 };
	struct jm_fence out = { .fd = -1, .stream = s->stream };
	/* The JM completion handler publishes the new HEAD, if any, to GPU
	 * BM. Queue both layers before the trigger so JS0 advances in place.
	 */
	struct jm_job jobs[] = {
		{ .seq = 5 * frame + 1, .a = { .jc = PTR(s->chain), .id = 1, .extres = PTR(&ext[0]),
			.count = 1, .request = 1 | (1 << 8) } }, /* fragment, external resource */
		{ .seq = 5 * frame + 2, .a = { .jc = PTR(s->chain) + 64, .id = 2, .dep = { 1, 1 },
			.extres = PTR(&ext[1]), .count = 1, .request = 1 | (1 << 8) } },
		{ .seq = 5 * frame + 3, .a = { .jc = PTR(&out), .id = 3, .dep = { 2, 1 },
			.request = 0x202 } }, /* soft fence trigger */
	};
	struct kbase_ioctl_job_submit submit = { .addr = PTR(jobs), .nr_atoms = ARRAY_SIZE(jobs), .stride = sizeof(*jobs) };
	struct sync_file_info info = {};

	CHECK(!ioctl(s->gpu, KBASE_IOCTL_JOB_SUBMIT, &submit) && out.fd >= 0);
	jm_events(s->gpu, 1, ARRAY_SIZE(jobs));
	CHECK(!ioctl(out.fd, SYNC_IOC_FILE_INFO, &info) && info.status == 1 && info.num_fences == 1);
	check_signal(out.fd, 1);
}

/* Ask Mali to wait on the hardware composer's release fence before the
 * next commit (or suspend). No completion can be posted until that commit.
 */
static void jm_wait(struct scanout *s, int fence, int seq)
{
	struct kbase_ioctl_fence_validate valid = { .fd = fence };
	struct jm_fence in = { .fd = fence, .stream = -1 };
	struct jm_job job = { .seq = seq, .a = { .id = 4, .jc = PTR(&in), .request = 0x203 } };
	struct kbase_ioctl_job_submit sub = { .addr = PTR(&job), .nr_atoms = 1, .stride = sizeof(job) };
	struct pollfd p = { .fd = s->gpu, .events = POLLIN };

	CHECK(!ioctl(s->gpu, KBASE_IOCTL_FENCE_VALIDATE, &valid));
	CHECK(!ioctl(s->gpu, KBASE_IOCTL_JOB_SUBMIT, &sub));
	check_signal(fence, 0);
	CHECK(!poll(&p, 1, 0));
}

static void jm_stop(struct scanout *s)
{
	CHECK(!munmap(s->chain, 4096) && !munmap(s->tracking, 4096));
	CHECK(!close(s->stream) && !close(s->gpu));
}

#ifndef GR_HWC
static void scanout_start(struct scanout *s)
{
	static const char * const heaps[] = {
		"/dev/dma_heap/system", "/dev/dma_heap/system-uncached",
		"/dev/dma_heap/mtk_mm", "/dev/dma_heap/mtk_mm-uncached",
	};

	jm_start(s);
	for (int i = 0; i < ARRAY_SIZE(heaps); i++)
		attach_fb(s, i, heaps[i]);
}

static void scanout_stop(struct scanout *s)
{
	for (int i = 0; i < 4; i++) {
		struct shared_fb *b = &s->pair[i / 2][i % 2];
		struct drm_gem_close gem = { .handle = b->handle };

		check_pixels(b->dma, i, 0);
		CHECK(!ioctl(fd, DRM_IOCTL_MODE_RMFB, &b->fb));
		CHECK(!ioctl(fd, DRM_IOCTL_GEM_CLOSE, &gem));
		CHECK(!munmap(b->gpu_va, buffer.size) && !close(b->dma));
	}
	jm_stop(s);
	printf("KMS_PRIME:bits=%d UK=11.38 heaps=4 reexport=4 JS0=8 trigger=4 wait=4 ctx=%u\n",
	       BITS, s->context);
}
#endif

#endif
