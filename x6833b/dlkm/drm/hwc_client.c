// SPDX-License-Identifier: GPL-2.0-only
/* Only for the pinned X6833B V753 64-bit composer in the diskless guest. */
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define CHECK(test) do { if (!(test)) { \
	fprintf(stderr, "HWC_FAIL:%d %s errno=%d\n", __LINE__, #test, errno); exit(1); \
} } while (0)

static void *symbol(void *library, const char *name)
{
	void *ptr = dlsym(library, name);

	if (!ptr)
		fprintf(stderr, "%s\n", dlerror());
	CHECK(ptr);
	return ptr;
}

#define RESOURCE(name) symbol(lib, "_ZN15DrmModeResource" name)

#ifdef GR_HWC
void gralloc_hwc(void *lib, void *device, void *resources, int fd);
#endif

int main(int argc, char **argv)
{
	uint32_t master = 0, ids[8] = {}, dim = 0, caps[3] = {};
	struct {
		uint64_t ptr[4];
		uint32_t count[4], limits[4];
	} res = { .ptr = { (uintptr_t)ids }, .count = { 8 } };
	int control = argc == 2 && !strcmp(argv[1], "control");

	setvbuf(stdout, NULL, _IONBF, 0);
	void *lib = dlopen("hwcomposer.mtk_common.so", RTLD_NOW | RTLD_LOCAL);
	if (!lib)
		fprintf(stderr, "%s\n", dlerror());
	CHECK(lib);
	void *(*get)(void) = RESOURCE("11getInstanceEv");
	int (*fd)(void *) = RESOURCE("5getFdEv");
	void *(*display)(void *, uint64_t) = RESOURCE("10getDisplayEm");
	int (*modes)(void *, uint64_t) = RESOURCE("13getNumConfigsEm");
	int (*width)(void *, uint64_t, uint32_t) = RESOURCE("8getWidthEmj");
	int (*height)(void *, uint64_t, uint32_t) = RESOURCE("9getHeightEmj");
	int (*hz)(void *, uint64_t, uint32_t) = RESOURCE("10getRefreshEmj");
	int (*planes)(void *) = symbol(lib, "_ZN11DrmModeCrtc11getPlaneNumEv");
	int (*check)(void *) = symbol(lib, "_ZN9DrmObject13checkPropertyEv");
	void *(*dev)(void) = symbol(lib, "_ZN9DrmDevice11getInstanceEv");
	int (*create)(void *, uint64_t, unsigned int, unsigned int, int) =
		symbol(lib, "_ZN9DrmDevice20createOverlaySessionEmjj13HWC_DISP_MODE");
	int (*destroy)(void *, uint64_t) = symbol(lib, "_ZN9DrmDevice21destroyOverlaySessionEm");
	int (*blank)(void *, uint64_t, int, _Bool) = RESOURCE("12blankDisplayEmib");
	void *(*pq)(void) = symbol(lib, "_ZN11PqDeviceDrm11getInstanceEv");
	int (*identity)(void *) = symbol(lib, "_ZN11PqDeviceDrm21getCcorrIdentityValueEv");

	/* DrmDevice already calls connectAllDisplay(). Calling it twice appends
	 * a duplicate set of planes to its internal list.
	 */
	CHECK(dev());
	void *r = get();
	CHECK(r && r == get() && fd(r) >= 0);
	CHECK(!ioctl(fd(r), 0xc004644cU, &master) && master == 1);
	void *lcd = display(r, 0);
	CHECK(lcd);
	int props = check(lcd), num = planes(lcd), count = modes(r, 0);
	printf("HWC_PRIMARY:master=1 props=%d planes=%d modes=%d\n", props, num, count);
	CHECK(props == (control ? -EINVAL : 0) && num == 15 && count == 3);
	for (int i = 0; i < count; i++) {
		int w = width(r, 0, i), h = height(r, 0, i), f = hz(r, 0, i);

		printf("HWC_MODE:%d %dx%d %d\n", i, w, h, f);
		CHECK(w == 1080 && h == 2460 && f == 120 - 30 * i);
	}
	CHECK(!ioctl(fd(r), 0xc04064a0U, &res));
	/* initDimFbId stores the return from its own C8 ADDFB2 here. */
	memcpy(&dim, (char *)r + 0x80, sizeof(dim));
	CHECK(res.count[0] == 1 && dim && ids[0] == dim);
	CHECK(!ioctl(fd(r), 0xc00c6494U, caps));
	CHECK(caps[0] == 13 && caps[1] == 1 && caps[2] == 1);
	CHECK(pq() && identity(pq()) == 2048);
	puts("HWC_FB:dim=1 ccorr=13 linear=1 identity=2048");
	CHECK(!create(dev(), 0, 1080, 2460, 1));
#ifdef GR_HWC
	gralloc_hwc(lib, dev(), r, fd(r));
#endif
	CHECK(!blank(r, 0, 0, 0));
	CHECK(!blank(r, 0, 2, 0));
	CHECK(!destroy(dev(), 0));
	puts("HWC_READY:session=1 off=1 on=1 destroyed=1");
	/* Like an init service, remain alive until the supervisor sends SIGTERM.
	 * Returning from main instead triggers a vendor HWCMediator destructor
	 * abort in this standalone process. Test that case separately.
	 */
	for (;;)
		pause();
}
