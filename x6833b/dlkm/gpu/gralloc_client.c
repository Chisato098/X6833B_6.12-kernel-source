// SPDX-License-Identifier: GPL-2.0-only
/* QEMU only. Fields shared by the two pinned V753 gralloc ABIs. */
#include <dlfcn.h>
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "GR_FAIL:%d errno=%d %s\n", \
					 __LINE__, errno, #x); exit(1); } } while (0)
#define PREMULT 0x0a00000000000001ULL
#define BITS ((int)sizeof(void *) * 8)

struct descriptor {
	uint32_t magic, width, height, pad;
	uint64_t producer, consumer, format;
	uint32_t layers, scratch[80];
};

struct handle {
	int version, fds, ints, ge, dma, attr;
	uint32_t flags, width, height, format, stride, rows, opaque[70];
};

_Static_assert(sizeof(struct handle) == (3 + 3 + 76) * 4, "V753 native handle");

static void inspect(const struct handle *h, int k)
{
	char path[64], target[128] = {}, line[128], heap[64] = {};

	CHECK(h->version == 12 && h->fds == 3 && h->ints == 76);
	CHECK(h->ge >= 0 && h->dma >= 0 && h->dma != h->ge && h->attr == -1);
	CHECK(h->width == 1080 && h->height == 2460 && h->format == 1);
	CHECK(h->stride == 1088 && h->rows == 2460 && lseek64(h->dma, 0, SEEK_END) == 10706944);
	snprintf(path, sizeof(path), "/proc/self/fd/%d", h->ge);
	CHECK(readlink(path, target, sizeof(target) - 1) > 0 && strstr(target, "gralloc_extra"));
	snprintf(path, sizeof(path), "/proc/self/fdinfo/%d", h->dma);
	FILE *f = fopen(path, "r");
	CHECK(f);
	while (fgets(line, sizeof(line), f))
		if (sscanf(line, "exp_name: %63s", heap) == 1)
			break;
	CHECK(!fclose(f));
	printf("GR_BUFFER:%d case=%d heap=%s stride=%u ged=1\n", BITS, k, heap, h->stride);
	CHECK(!strcmp(heap, "mtk_mm") || !strcmp(heap, "mtk_mm-uncached"));
}

#ifdef GR_HWC
#include "../drm/hwc_frames.h"

/* OverlayPortParam and FbCacheInfo are private to the V753 ARM64 HWC.
 * Exercise its cache predicate and its actual PRIME/ADDFB2 calls. The
 * cache object here stays empty; we own and remove each created FB.
 */
static uint32_t create(void *lib, void *device, const struct handle *h, int k)
{
	uint32_t input[128] __attribute__((aligned(8))) = {};
	uint64_t cached[10] = {}, display = 0, layer = 0;
	void (*init)(void *, const void *) = dlsym(lib, "_ZN9DrmDevice11FbCacheInfoC1EPK16OverlayPortParam");
	_Bool (*same)(void *, const void *) = dlsym(lib, "_ZN9DrmDevice11FbCacheInfo11paramIsSameEPK16OverlayPortParam");
	void (*add)(void *, void *, const uint64_t *, const uint64_t *) =
		dlsym(lib, "_ZN9DrmDevice10createFbIdEP16OverlayPortParamRKmS3_");

	CHECK(init && same && add);
	input[0x18 / 4] = h->stride;
	input[0x20 / 4] = h->format;
	input[0x68 / 4] = (k & 1) ? 2 : 1;
	input[0x78 / 4] = h->dma;
	input[0x13c / 4] = h->width;
	input[0x140 / 4] = h->height;
	input[0x150 / 4] = k + 1;
	init(cached, input);
	CHECK(same(cached, input));
	input[0x68 / 4] ^= 3;
	CHECK(same(cached, input)); /* blend alone is not in paramIsSame */
	input[0x68 / 4] ^= 3;
	const unsigned int fields[] = { 0x18, 0x20, 0x5d, 0x13c, 0x140 };
	for (unsigned int i = 0; i < sizeof(fields) / sizeof(*fields); i++) {
		unsigned char *byte = (unsigned char *)input + fields[i];

		*byte ^= 1;
		CHECK(!same(cached, input));
		*byte ^= 1;
	}
	CHECK(same(cached, input));
	add(device, input, &display, &layer);
	return input[0x144 / 4];
}

void gralloc_hwc(void *lib, void *device, void *resources, int fd)
{
	void (*remove_fb)(void *, unsigned int) = dlsym(lib, "_ZN15DrmModeResource8removeFbEj");
	CHECK(remove_fb);
#else
static uint32_t create(int fd, const struct handle *h, int k)
{
	struct drm_prime_handle prime = { .fd = h->dma };
	struct drm_mode_fb_cmd2 fb = {
		.width = h->width, .height = h->height, .pixel_format = DRM_FORMAT_ABGR8888,
		.flags = DRM_MODE_FB_MODIFIERS, .pitches = { h->stride * 4 },
		.modifier = { (k & 1) ? PREMULT : 0 },
	};

	CHECK(!ioctl(fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &prime) && prime.handle);
	fb.handles[0] = prime.handle;
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb));
	struct drm_gem_close gem = { .handle = prime.handle };
	CHECK(!ioctl(fd, DRM_IOCTL_GEM_CLOSE, &gem));
	return fb.fb_id;
}

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	int fd = open("/dev/card0", O_RDWR | O_CLOEXEC);
	CHECK(fd >= 0);
#endif
	void *gr = dlopen("gralloc.common.so", RTLD_NOW | RTLD_LOCAL);
	if (!gr)
		fprintf(stderr, "%s\n", dlerror());
	CHECK(gr);
	int (*alloc)(struct descriptor *, struct handle **) =
		dlsym(gr, "_Z28mali_gralloc_buffer_allocateP19buffer_descriptor_tPP16private_handle_t");
	int (*release)(struct handle *) = dlsym(gr, "_Z24mali_gralloc_buffer_freeP16private_handle_t");
	CHECK(alloc && release);
	for (int k = 0; k < 4; k++) {
		struct descriptor desc = {
			.width = 1080, .height = 2460, .layers = 1, .format = 1,
			.producer = (k & 1) ? 0x200 : 0x30, .consumer = (k & 2) ? 0x900 : 0x800,
		};
		struct handle *h = NULL;
		struct drm_mode_fb_cmd2 fb = {};

		CHECK(!alloc(&desc, &h) && h);
		inspect(h, k);
		int ge = h->ge, dma = h->dma;
#ifdef GR_HWC
		fb.fb_id = create(lib, device, h, k);
#else
		fb.fb_id = create(fd, h, k);
#endif
		CHECK(fb.fb_id && !ioctl(fd, DRM_IOCTL_MODE_GETFB2, &fb) && fb.handles[0]);
		CHECK(fb.width == h->width && fb.height == h->height && fb.pitches[0] == 4352);
		CHECK(fb.pixel_format == DRM_FORMAT_ABGR8888 && fb.modifier[0] == ((k & 1) ? PREMULT : 0));
		struct drm_gem_close gem = { .handle = fb.handles[0] };
		CHECK(!ioctl(fd, DRM_IOCTL_GEM_CLOSE, &gem));
#ifdef GR_HWC
		remove_fb(resources, fb.fb_id);
#else
		CHECK(!ioctl(fd, DRM_IOCTL_MODE_RMFB, &fb.fb_id));
#endif
		CHECK(ioctl(fd, DRM_IOCTL_MODE_GETFB2, &fb) == -1 && errno == ENOENT);
		CHECK(!release(h));
		free(h);
		CHECK(fcntl(ge, F_GETFD) == -1 && errno == EBADF);
		CHECK(fcntl(dma, F_GETFD) == -1 && errno == EBADF);
	}
#ifdef GR_HWC
	puts("GR_CACHE:match=4 blend=4 mismatch=20 fb=4 removed=4");
	hwc_frames(lib, device, alloc, release, fd);
#else
	CHECK(!close(fd));
	printf("GR_PRIME:%d fb=4 removed=4\n", BITS);
	return 0;
#endif
}
