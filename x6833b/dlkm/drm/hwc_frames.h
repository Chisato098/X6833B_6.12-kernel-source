/* SPDX-License-Identifier: GPL-2.0-only */
/* QEMU only: call the pinned V753 AArch64 composer on its primary session. */
#include <poll.h>
#include <sys/mman.h>
#include "hwc_legacy.h"

#define PTR(x) ((uint64_t)(uintptr_t)(x))
#define ARRAY_SIZE(a) ((int)(sizeof(a) / sizeof((a)[0])))

static void check_signal(int fd, int ready)
{
	struct pollfd p = { .fd = fd, .events = POLLIN };

	CHECK(fd >= 0 && poll(&p, 1, ready ? 3000 : 0) == ready);
	if (ready)
		CHECK(p.revents == POLLIN && !close(fd));
}

#include "scanout.h"

struct prepare {
	int layer, dma, unused, index, fence, has_sf, sf_index, sf_fence;
};

static unsigned ovl(int fd, unsigned offset)
{
	CHECK(!ioctl(fd, 0xc0046457U, &offset));
	return offset;
}

static void hwc_frames(void *lib, void *dev, int (*alloc)(struct descriptor *, struct handle **),
		       int (*release)(struct handle *), int fd)
{
	int (*query)(void *, void *) = dlsym(lib, "_ZN9DrmDevice15queryValidLayerEPv");
	int (*extra)(const struct handle *, int, void *) = dlsym(lib, "gralloc_extra_query");
	void (*setup)(void *, void *) = dlsym(lib, "_ZN9HWCBuffer18setupPrivateHandleEPNSt3__1"
		"12basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEE");
	void (*input)(void *, uint64_t, struct prepare *) =
		dlsym(lib, "_ZN9DrmDevice19prepareOverlayInputEmP19OverlayPrepareParam");
	void (*present)(void *, uint64_t, struct prepare *) =
		dlsym(lib, "_ZN9DrmDevice26prepareOverlayPresentFenceEmP19OverlayPrepareParam");
	/* Non-trivial C++ arguments are passed indirectly on AArch64. */
	void (*update)(void *, uint64_t, uint32_t **, unsigned, void *) =
		dlsym(lib, "_ZN9DrmDevice19updateOverlayInputsEmPKP16OverlayPortParamjN7android2spI14ColorTransformEE");
	int (*trigger)(void *, uint64_t, int, int, int, int, unsigned, const unsigned *, const unsigned *,
		       unsigned, uint32_t **, void *, void *) = dlsym(lib,
		"_ZN9DrmDevice21triggerOverlaySessionEmiiiijRKjS1_jPKP16OverlayPortParam"
		"N7android2spI14ColorTransformEEN14IOverlayDevice19TriggerOverlayParamE");
	struct scanout s = {};
	struct handle *h[4] = {};
	int last[2] = { -1, -1 };
	uint64_t color = 0;
	unsigned zero = 0;
	const unsigned sizes[] = { 10891264, 10706944 };
	uint32_t visible[4];

	CHECK(query && extra && setup && input && present && update && trigger);
	jm_start(&s);
	for (int k = 0; k < 4; k++) {
		struct descriptor desc = {
			.width = 1080, .height = 2460, .layers = 1, .format = 1,
			.producer = 0x200, .consumer = 0x900,
		};
		struct shared_fb *b = &s.pair[k / 2][k % 2];
		union kbase_ioctl_mem_import imp = { .in = {
			.flags = (1 << 2) | (1 << 3) | (1 << 18), .phandle = PTR(&b->dma), .type = 2,
		} };
		/* Explicit Mali internal RGBA format: AFBC, split, wide, sparse.
		 * Linear stride fields are zero for AFBC. Plane 0 carries the
		 * allocated dimensions and byte pitch in both native handles.
		 */
		if (!(k & 1)) {
			desc.format = 0xf0001;
			desc.producer |= 1ULL << 52;
		}
		CHECK(!alloc(&desc, &h[k]) && h[k] && h[k]->fds == 3 && h[k]->ints == 76);
		CHECK(h[k]->width == 1080 && h[k]->height == 2460 && h[k]->opaque[29] == 4352);
		if (k & 1)
			CHECK(h[k]->format == 1 && h[k]->stride == 1088 && h[k]->rows == 2460);
		else
			CHECK(h[k]->format == 0xf0001 && !h[k]->stride && !h[k]->rows &&
			      h[k]->opaque[30] == 1088 && h[k]->opaque[31] == 2464);
		/* Pinned V753 HWCBuffer: non-cached handle at +8, PrivateHandle
		 * at +0x40. No layer name or buffer cache in this process.
		 */
		uint32_t hwc[1024] __attribute__((aligned(8))) = {};

		memcpy(hwc + 2, &h[k], sizeof(h[k]));
		setup(hwc, NULL);
		CHECK(hwc[23] == 1080 && hwc[24] == 2460 && hwc[25] == 2460 &&
		      hwc[27] == h[k]->stride && hwc[31] == h[k]->format);
		visible[k] = hwc[25];
		b->dma = h[k]->dma;
		CHECK(lseek64(b->dma, 0, SEEK_END) == sizes[k & 1]);
		CHECK(!ioctl(s.gpu, KBASE_IOCTL_MEM_IMPORT, &imp));
		CHECK((imp.out.flags & (1 << 14)) && imp.out.va_pages == sizes[k & 1] / 4096);
		b->gpu_va = mmap(NULL, sizes[k & 1], PROT_NONE, MAP_SHARED, s.gpu, imp.out.gpu_va);
		CHECK(b->gpu_va != MAP_FAILED);
	}
	for (int i = 0; i < 6; i++) {
		int n = i < 4 ? 2 : 1;
		struct layer data[2] = {};
		struct hwc_frame frame = { .layers = { data }, .mode = { 1 }, .count = { n },
			.head = { -1, -1, -1 }, .tail = { -1, -1, -1 } };
		uint32_t port[2][128] __attribute__((aligned(8))) = {};
		uint32_t *ports[2] = { port[0], port[1] };
		struct prepare in[2] = {}, out = { .fence = -1 };
		uint64_t params[16] = { [2] = UINT32_MAX };

		jm_render(&s, s.pair[i % 2], i);
		for (int j = 0; j < n; j++) {
			data[j].format = DRM_FORMAT_ABGR8888;
			data[j].ext = -1;
			data[j].compress = !j;
			data[j].width = data[j].sw = 1080;
			data[j].height = data[j].sh = 2460;
		}
		CHECK(query(dev, &frame) == 1 && frame.index == 9U + i && frame.weight == 400U * n);
		CHECK(data[0].width == 1080 && data[0].height == 2460 && data[0].compress);
		present(dev, 0, &out);
		CHECK(out.index == 11 + i);
		check_signal(out.fence, 0);
		for (int j = 0; j < n; j++) {
			int k = 2 * (i % 2) + j;
			uint32_t *a = port[j];

			in[j] = (struct prepare){ .layer = j, .dma = h[k]->dma, .fence = -1 };
			input(dev, 0, &in[j]);
			CHECK(in[j].index == 9 + i);
			check_signal(in[j].fence, 0);
			a[0] = 1;
			a[0x18 / 4] = h[k]->opaque[29] / 4;
			/* Exercise all three VPITCH inputs with the same FBs. The old
			 * vertical stride query (13) returns zero for wide AFBC, but
			 * HWCBuffer substitutes the visible height in this guest.
			 */
			uint32_t rows = UINT32_MAX;
			CHECK(!extra(h[k], 13, &rows) && rows == (j ? 2460U : 0U));
			a[0x1c / 4] = j || i < 2 ? rows : i < 4 ? h[k]->opaque[31] : visible[k];
			a[0x20 / 4] = 1;
			a[0x30 / 4] = a[0x40 / 4] = a[0x13c / 4] = h[k]->width;
			a[0x34 / 4] = a[0x44 / 4] = a[0x140 / 4] = h[k]->height;
			a[0x4c / 4] = in[j].index;
			a[0x60 / 4] = j;
			a[0x64 / 4] = j ? 128 + i : 255;
			a[0x68 / 4] = j ? 2 : 1;
			a[0x78 / 4] = h[k]->dma;
			a[0x138 / 4] = data[j].compress;
			a[0x148 / 4] = k + 1;
			a[0x150 / 4] = j + 1;
		}
		update(dev, 0, ports, n, &color);
		CHECK(port[0][0x144 / 4] && (n == 1 || port[1][0x144 / 4]));
		if (i)
			jm_wait(&s, last[0], 5 * i + 4);
		CHECK(!trigger(dev, 0, out.index, -1, frame.hrt_num, 0, 0, &zero, &frame.index,
			       n, ports, &color, params));
		check_signal(out.fence, 1);
		CHECK(ovl(fd, 0x2c) == (n == 2 ? 0x103U : 0x101U) && ovl(fd, 0x102c) == 0x100);
		CHECK(ovl(fd, 0x24) == 0x07000011 && ovl(fd, 0x1024) == 0x07000005);
		CHECK(ovl(fd, 0xc0) == 1 && ovl(fd, 0x30) == 0x010020ff);
		if (n == 2)
			CHECK(ovl(fd, 0x50) == 0x02803180U + i);
		CHECK(ovl(fd, 0x38) == ((2460 << 16) | 1088) && ovl(fd, 0x4c) == 0x800);
		CHECK(ovl(fd, 0x44) == 4352 * 8 && ovl(fd, 0xf48) == 34 * 16);
		CHECK(ovl(fd, 0xf40) - ovl(fd, 0xf44) == 164 * 1024);
		if (i)
			jm_events(s.gpu, 4, 1);
		for (int j = 0; j < 2; j++) {
			if (last[j] >= 0)
				check_signal(last[j], 1);
			last[j] = j < n ? in[j].fence : -1;
		}
	}
	uint64_t params[16] = {};
	jm_wait(&s, last[0], 34);
	update(dev, 0, NULL, 0, &color);
	CHECK(!trigger(dev, 0, -1, -1, 0, 0, 0, &zero, &zero, 0, NULL, &color, params));
	jm_events(s.gpu, 4, 1);
	check_signal(last[0], 1);
	CHECK(last[1] == -1);
	for (int k = 0; k < 4; k++) {
		CHECK(!munmap(s.pair[k / 2][k % 2].gpu_va, sizes[k & 1]));
		CHECK(!release(h[k]));
		free(h[k]);
	}
	jm_stop(&s);
	puts("GR_AFBC:zero=2 explicit=2 hwc2460=2 header=167936");
	puts("GR_FRAMES:hrt=6 afbc=6 linear=4 JS0=12 inputs=10 presents=6 waits=6");
}
