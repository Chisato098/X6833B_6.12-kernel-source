// SPDX-License-Identifier: GPL-2.0-only
/* Independent, pointer-width-sensitive 5.10 client for the virtual DRM node. */
#include <nolibc.h>

static void check(int ok, int line)
{
	if (!ok) {
		printf("DRM_FAIL:line=%d errno=%d\n", line, errno);
		exit(1);
	}
}

#define CHECK(expr) check(!!(expr), __LINE__)
#define BITS ((int)sizeof(void *) * 8)
#define LAYERS (BITS == 64 ? 0xc0a86445U : 0xc0886445U)
#define PANELS (BITS == 64 ? 0xc020649aU : 0xc014649aU)
#define PAGE 4096

struct layer {
	uint32_t ovl, format;
	int dataspace;
	uint32_t x, y, width, height;
	int ext;
	uint32_t sx, sy, sw, sh, caps, clip;
	uint8_t compress, secure;
	uint16_t pad;
};

struct request {
	struct layer *layers[4];
	int mode[4], mode_idx[4], count[4], head[4], tail[4];
	int hrt_num;
	uint32_t display, list;
	int res;
	uint32_t weight, index;
	void *mml[4];
};

struct panels {
	int count, def;
	uint32_t *ids;
	char **names;
	uint32_t *reserved;
};

_Static_assert(sizeof(struct layer) == 60, "layer");
_Static_assert(sizeof(struct request) == (BITS == 64 ? 168 : 136), "request");
_Static_assert(sizeof(struct panels) == (BITS == 64 ? 32 : 20), "panels");

/* End each object immediately before a non-accessible page. */
static void *guarded(int size)
{
	int pages = (size + PAGE - 1) / PAGE;
	char *base = mmap(NULL, (pages + 1) * PAGE, PROT_READ | PROT_WRITE,
			  MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);

	if (base == MAP_FAILED || syscall(__NR_mprotect, base + pages * PAGE, PAGE, PROT_NONE))
		exit(2);
	return base + pages * PAGE - size;
}

static int layers(int fd)
{
	struct request *req = guarded(sizeof(*req));
	struct layer *saved[4] = {};

	req->hrt_num = 37;
	req->list = 9;
	req->count[0] = 3;
	req->count[3] = 2;
	for (int i = 0; i < 4; i++) {
		req->head[i] = req->tail[i] = -1;
		req->mode_idx[i] = i + 1;
		if (!req->count[i])
			continue;
		req->mode[i] = 1;
		saved[i] = req->layers[i] = guarded(req->count[i] * sizeof(struct layer));
		req->mml[i] = guarded(288 * req->count[i]);
		memset(req->mml[i], 0xa5, 288 * req->count[i]);
		for (int j = 0; j < req->count[i]; j++) {
			uint32_t tag = 32 * i + j;

			saved[i][j] = (struct layer){tag, 100 + tag, -7, 13, 15, 1080, 2460, -1,
				11, 17, 120, 200, 2, 22 + tag, j & 1, i & 1, 0xa5a5};
		}
	}
	CHECK(ioctl(fd, LAYERS, NULL) < 0 && errno == EFAULT);
	CHECK(ioctl(fd, LAYERS ^ 0x10000, req) < 0 && errno == EINVAL);
	CHECK(ioctl(fd, LAYERS ^ 0x40000000, req) < 0 && errno == EINVAL);
	CHECK(ioctl(fd, LAYERS ^ 0x100, req) < 0 && errno == ENOTTY);
	req->display = 4;
	CHECK(ioctl(fd, LAYERS, req) < 0 && errno == EINVAL);
	req->display = 0;
	req->count[0] = -1;
	CHECK(ioctl(fd, LAYERS, req) < 0 && errno == EINVAL);
	req->count[0] = 21;
	CHECK(ioctl(fd, LAYERS, req) < 0 && errno == EINVAL);
	req->count[0] = 3;
	req->head[3] = 0;
	req->tail[3] = 2;
	CHECK(ioctl(fd, LAYERS, req) < 0 && errno == EINVAL);
	req->head[3] = req->tail[3] = -1;
	req->mode_idx[0] = -1;
	CHECK(ioctl(fd, LAYERS, req) < 0 && errno == EINVAL);
	req->mode_idx[0] = 1;
	req->layers[3] = saved[3] + 1;
	CHECK(ioctl(fd, LAYERS, req) < 0 && errno == EFAULT);
	req->layers[3] = saved[3];
	saved[3][1].caps = 0x200;
	CHECK(ioctl(fd, LAYERS, req) < 0 && errno == EOPNOTSUPP);
	saved[3][1].caps = 2;
	CHECK(ioctl(fd, LAYERS, req) == 0);
	CHECK(req->hrt_num == 91 && req->weight == 92 && req->index == 93 && req->list == 9);
	CHECK(req->count[0] == 3 && req->count[3] == 2);
	for (int i = 0; i < 4; i++) {
		CHECK(req->layers[i] == saved[i]);
		if (!req->count[i])
			continue;
		CHECK(req->head[i] == 0 && req->tail[i] == req->count[i] - 1);
		for (int j = 0; j < req->count[i]; j++) {
			struct layer *l = &saved[i][j];

			CHECK(l->ovl == 1024 + 32 * i + j && l->clip == 31);
			CHECK(l->compress == !(j & 1) && l->secure == !(i & 1) && !l->pad);
		}
		for (int j = 0; j < req->count[i] * 288; j++)
			CHECK(((uint8_t *)req->mml[i])[j] == 0xa5);
	}
	printf("DRM_PASS:bits=%d %s=%d\n", BITS, __func__, (int)sizeof(*req));
	return 0;
}

static int panel_info(int fd, int render)
{
	struct panels *p = guarded(sizeof(*p));
	uint32_t *ids = guarded(2 * sizeof(*ids));
	char **names = guarded(2 * sizeof(*names));
	uint32_t reserved = 0x12345678;

	CHECK(ioctl(render, PANELS, NULL) < 0 && errno == EACCES);
	CHECK(ioctl(fd, PANELS, NULL) < 0 && errno == EFAULT);
	CHECK(ioctl(fd, PANELS, p) < 0 && errno == EINVAL);
	p->count = 6;
	CHECK(ioctl(fd, PANELS, p) < 0 && errno == EINVAL);
	p->count = 1;
	CHECK(ioctl(fd, PANELS, p) < 0 && errno == EAGAIN);
	p->count = -1;
	CHECK(ioctl(fd, PANELS, p) == 0 && p->count == 2 && p->def == 43);
	p->ids = ids;
	p->names = names;
	p->reserved = &reserved;
	names[0] = guarded(64);
	CHECK(ioctl(fd, PANELS, p) < 0 && errno == EFAULT);
	names[1] = guarded(64);
	CHECK(ioctl(fd, PANELS, p) == 0);
	CHECK(p->ids == ids && p->names == names && p->reserved == &reserved);
	CHECK(ids[0] == 42 && ids[1] == 43 && reserved == 0x12345678);
	CHECK(!strcmp(names[0], "virt-primary") && !strcmp(names[1], "virt-secondary"));
	CHECK(!names[0][63] && !names[1][63]);
	printf("DRM_PASS:bits=%d panels=%d\n", BITS, (int)sizeof(*p));
	return 0;
}

static int unchanged(int fd)
{
	uint32_t *s = guarded(16), *hist = guarded(7268);
	void *bsp = guarded(BITS == 64 ? 368 : 168);

	s[0] = 17;
	CHECK(ioctl(fd, 0xc010644a, s) == 0);
	CHECK(s[0] == 17 && s[1] == 120 && s[2] == 68000 && s[3] == 154000);
	hist[1] = 32;
	CHECK(ioctl(fd, 0xdc646486, hist) == 0 && hist[0] == 27 && hist[1816] == 51);
	CHECK(ioctl(fd, BITS == 64 ? 0xc1706445 : 0xc0a86445, bsp) < 0 && errno == ENODATA);
	CHECK(ioctl(fd, BITS == 64 ? 0xc220644e : 0xc1e0644e, bsp) < 0 && errno == EINVAL);
	printf("DRM_PASS:bits=%d prefix-and-dispatch\n", BITS);
	return 0;
}

static int permissions(int master)
{
	pid_t pid = fork();
	int status;

	CHECK(pid >= 0);
	if (!pid) {
		int other;

		CHECK(close(master) == 0);
		CHECK(!syscall(__NR_setuid, 1000));
		other = open("/dev/card0", O_RDWR);
		CHECK(other >= 0);
		CHECK(ioctl(other, LAYERS, NULL) < 0 && errno == EACCES);
		exit(0);
	}
	CHECK(waitpid(pid, &status, 0) == pid && status == 0);
	printf("DRM_PASS:bits=%d %s\n", BITS, __func__);
	return 0;
}

int main(void)
{
	int fd = open("/dev/card0", O_RDWR);
	int render = open("/dev/renderD128", O_RDWR);

	CHECK(fd >= 0 && render >= 0);
	CHECK(!permissions(fd));
	CHECK(!layers(fd));
	CHECK(!panel_info(fd, render));
	CHECK(!unchanged(fd));
	CHECK(!close(render) && !close(fd));
	return 0;
}
