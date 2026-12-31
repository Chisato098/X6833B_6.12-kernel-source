// SPDX-License-Identifier: GPL-2.0-only
/* Independent, pointer-width-sensitive 5.10 client for the virtual DRM node. */
#include <nolibc.h>
#include "hwc_legacy.h"

static void check(int ok, int line)
{
	if (!ok) {
		printf("DRM_FAIL:line=%d errno=%d\n", line, errno);
		exit(1);
	}
}

#define CHECK(expr) check(!!(expr), __LINE__)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define PANELS (BITS == 64 ? 0xc020649aU : 0xc014649aU)
#define PAGE 4096

struct panels {
	int count, def;
	uint32_t *ids;
	char **names;
	uint32_t *reserved;
};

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
	struct hwc_frame *req = guarded(sizeof(*req));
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

/* HRT D0/M1/LN1/G(-1,-1), unused slot 3 was zero in all five phone failures. */
static void boot_frame(int fd)
{
	struct hwc_frame *req = guarded(sizeof(*req));
	struct layer *l = guarded(sizeof(*l));
	struct layer *unused = l + 1;

	req->mode[0] = 1;
	req->count[0] = 1;
	req->layers[0] = l;
	/* Neither the unused slot nor the disabled MML engine owns a buffer. */
	req->layers[3] = unused;
	req->mml[0] = unused;
	for (int i = 0; i < 3; i++)
		req->head[i] = req->tail[i] = -1;
	l->format = 0x34325258; /* DRM_FORMAT_XRGB8888 */
	l->width = l->sw = 1080;
	l->height = l->sh = 2460;
	l->ext = -1;
	req->tail[3] = 1;
	CHECK(ioctl(fd, LAYERS, req) < 0 && errno == EINVAL);
	req->tail[3] = -1;
	CHECK(ioctl(fd, LAYERS, req) < 0 && errno == EINVAL);
	req->head[3] = -1;
	req->tail[3] = 0;
	CHECK(ioctl(fd, LAYERS, req) < 0 && errno == EINVAL);
	req->head[3] = 0;
	req->weight = 400;
	CHECK(ioctl(fd, LAYERS, req) < 0 && errno == EINVAL);
	req->weight = 0;
	req->index = 1;
	CHECK(ioctl(fd, LAYERS, req) < 0 && errno == EINVAL);
	req->index = 0;
	req->head[0] = 0;
	req->tail[0] = 1;
	CHECK(ioctl(fd, LAYERS, req) < 0 && errno == EINVAL);
	for (int i = 0; i < 2; i++) {
		/* Also exercise active GLES layer zero, which is a real range. */
		req->head[0] = req->tail[0] = i - 1;
		req->list = i;
		req->weight = req->index = req->hrt_num = 0;
		l->ovl = 99;
		CHECK(ioctl(fd, LAYERS, req) == 0);
		CHECK(req->index == i + 1 && req->weight == 400 && !l->ovl);
		CHECK(req->head[0] == i - 1 && req->tail[0] == i - 1);
		CHECK(req->layers[0] == l && req->mml[0] == unused);
		CHECK(!req->count[3] && req->layers[3] == unused);
		CHECK(!req->head[3] && !req->tail[3]);
		CHECK(req->head[1] == -1 && req->tail[1] == -1);
	}
	printf("DRM_PASS:bits=%d boot-frame\n", BITS);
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
		CHECK(!ioctl(other, 0xc00c6475, guarded(12)));
		exit(0);
	}
	CHECK(waitpid(pid, &status, 0) == pid && status == 0);
	printf("DRM_PASS:bits=%d %s\n", BITS, __func__);
	return 0;
}

static void pq(int fd, int render)
{
	static const uint32_t cmds[] = {
		0xe004645d, 0xc080645f, 0xc03c6460, 0xc0046461, 0xc0046462,
		0xc8046463, 0xf4e06465, 0xc5e06466, 0xc0046467, 0xc004646a,
		0xc014646b, 0xc1246470, 0xc2d06471, 0xc1206472, 0xc0046473,
		0xc0086474, 0xc00c6475, 0xc0086483, 0xc0046489, 0xc00c6495,
		0xc0016498,
	};
	uint32_t *p = NULL;

	for (int i = 0; i < ARRAY_SIZE(cmds); i++) {
		uint32_t cmd = cmds[i];
		int size = (cmd >> 16) & 0x3fff;
		uint8_t *raw = guarded(size);
		uint32_t *w = (uint32_t *)raw;

		CHECK(ioctl(render, cmd, NULL) < 0 && errno == EACCES);
		CHECK(ioctl(fd, cmd ^ 0x10000, raw) < 0 && errno == EINVAL);
		CHECK(ioctl(fd, cmd ^ 0x80000000, raw) < 0 && errno == EINVAL);
		CHECK(ioctl(fd, cmd, raw + 1) < 0 && errno == EFAULT);
		switch (cmd & 0xff) {
		case 0x5d:
		case 0x63:
		case 0x65:
		case 0x66:
			raw[4] = 0xd9;
			raw[size - 1] = 0x71;
			break;
		case 0x60:
			w[0] = 1;
			CHECK(ioctl(fd, cmd, raw) < 0 && errno == EINVAL);
			w[0] = 0;
			break;
		case 0x6a:
		case 0x73:
			w[0] = 1;
			break;
		case 0x70:
			w[0] = 1;
			w[33] = 191;
			w[72] = 0x123;
			break;
		case 0x71:
		case 0x74:
		case 0x75:
			memset(raw, 0xa5, size);
			break;
		case 0x72:
			p = w;
			p[28] = 432;
			p[29] = 851;
			p[62] = 191;
			p[63] = 4095;
			p[65] = 1;
			p[66] = 33;
			p[67] = 4096;
			p[68] = 6501;
			p[69] = 8192;
			p[70] = p[71] = ~0U;
			break;
		case 0x83:
			w[1] = 32;
			CHECK(ioctl(fd, cmd, raw) < 0 && errno == EINVAL);
			w[1] = 1;
			break;
		case 0x95:
			w[2] = 2;
			CHECK(ioctl(fd, cmd, raw) < 0 && errno == EINVAL);
			w[2] = 1;
			break;
		case 0x98:
			raw[0] = 2;
			CHECK(ioctl(fd, cmd, raw) < 0 && errno == EINVAL);
			raw[0] = 1;
			break;
		}
		CHECK(!ioctl(fd, cmd, raw));
		if ((cmd & 0xff) == 0x62)
			CHECK(w[0] == 1789);
		if ((cmd & 0xff) == 0x75)
			CHECK(w[0] == 1080 && w[1] == 2460 && !w[2]);
		if ((cmd & 0xff) != 0x71)
			continue;
		CHECK(w[0] == 3 && w[1] == 3071 && (int)w[2] == -13 && w[3] == 14);
		CHECK(w[70] == 1 && w[71] == 0xa5a5a5a5 && w[72] == w[71] && w[73] == w[71]);
		CHECK(w[74] == 2 && w[75] == 5 && w[76] == 1 && !w[77]);
		for (int j = 0; j < 33; j++) {
			CHECK(w[4 + j] == 100 + j && w[37 + j] == 200 + j);
			CHECK(w[78 + j] == 300 + j && w[111 + j] == 400 + j);
		}
		for (int j = 0; j < 16; j++)
			CHECK(w[144 + j] == 500 + j && w[160 + j] == 600 + j);
		CHECK(w[176] == 1080 && w[177] == 2460 && w[178] == 1 && w[179] == w[71]);
	}
	CHECK(p && p[63] == 4095 && p[69] == 8192 && p[71] == ~0U);
	p[63] = 0;
	p[66] = 17;
	CHECK(!ioctl(fd, 0xc1206472, p) && p[29] == 851);
	p[63] = 4096;
	CHECK(ioctl(fd, 0xc1206472, p) < 0 && errno == EINVAL);
	p[63] = ~0U;
	CHECK(ioctl(fd, 0xc1206472, p) < 0 && errno == EINVAL);
	CHECK(ioctl(fd, 0xc0206477, guarded(32)) < 0 && errno == ENODATA);
	CHECK(ioctl(fd, 0xc00c6469, guarded(12)) < 0 && errno == EINVAL);
	printf("DRM_PASS:bits=%d %s=21\n", BITS, __func__);
}

/* The replay node also exposes the actual 6.12 layering callback. Compare
 * identical frames on both ABIs, including the ambiguous 168-byte command.
 */
struct bsp_layer {
	uint32_t prefix[14];
	uint64_t alloc_id;
	uint8_t compress, secure;
};

struct bsp_request {
	struct bsp_layer *layers[4];
	int mode[4], mode_idx[4], count[4], head[4], tail[4];
	uint32_t caps[4], frame[4];
	int hrt_num;
	uint32_t display, list;
	int res;
	uint32_t weight, index;
	void *mml[4];
#if __SIZEOF_POINTER__ == 8
	uint8_t extra[168];
#endif
};

_Static_assert(sizeof(struct bsp_layer) == 72, "BSP layer");
_Static_assert(sizeof(struct bsp_request) == (BITS == 64 ? 368 : 168), "BSP request");

static void replay(int fd)
{
	/* Mode indices 0/1/2 are 120/90/60 Hz on the NT36672E. Include
	 * multi-layer frames with and without a pre-composited GLES range.
	 */
	static const struct {
		int layers, mode_idx, head, tail;
	} frames[] = {
		{ 1, 0, -1, -1 }, { 1, 0, -1, -1 }, { 1, 0, -1, -1 },
		{ 1, 0, 0, 0 }, { 3, 0, -1, -1 }, { 4, 2, -1, -1 },
		{ 5, 1, 1, 3 }, { 8, 0, -1, -1 }, { 12, 2, 1, 10 },
		{ 20, 2, 0, 19 }, { 3, 1, -1, -1 }, { 2, 0, -1, -1 },
	};
	const int cases = ARRAY_SIZE(frames);
	unsigned int cmd = BITS == 64 ? 0xc1706445 : 0xc0a86445;
	unsigned int index = BITS == 32 ? 0 : cases * 2;
	/* The BSP checks the incoming overlay before reassigning it. */
	const uint32_t initial_ovl = 4;

	for (int iter = 0; iter < cases; iter++) {
		struct hwc_frame *old = guarded(sizeof(*old));
		struct bsp_request *bsp = guarded(sizeof(*bsp));
		int n = frames[iter].layers;

		old->layers[0] = guarded(n * sizeof(struct layer));
		bsp->layers[0] = guarded(n * sizeof(struct bsp_layer));
		bsp->mml[0] = guarded(n * 360);
		old->mml[0] = guarded(n * 288);
		old->mode[0] = bsp->mode[0] = 1;
		old->count[0] = bsp->count[0] = n;
		old->list = bsp->list = iter & 1;
		for (int i = 0; i < 3; i++) {
			old->head[i] = old->tail[i] = -1;
			bsp->head[i] = bsp->tail[i] = -1;
		}
		old->mode_idx[0] = bsp->mode_idx[0] = frames[iter].mode_idx;
		old->head[0] = bsp->head[0] = frames[iter].head;
		old->tail[0] = bsp->tail[0] = frames[iter].tail;
		for (int j = 0; j < n; j++) {
			struct layer *l = &old->layers[0][j];
			struct bsp_layer *b = &bsp->layers[0][j];

			l->ovl = initial_ovl;
			l->format = 0x34325258;
			l->width = l->sw = 1080;
			l->height = l->sh = 2460;
			l->ext = -1;
			l->compress = b->compress = iter == 2 || (iter == 11 && !j);
			if (iter == 10 && !j) {
				l->sw = 720;
				l->sh = 1640;
			}
			memcpy(b->prefix, l, sizeof(b->prefix));
		}
		if (!iter) {
			/* Reproduce the phone error on the strict BSP path. Its
			 * wrapper logs -EFAULT but returns 0 without assigning HRT.
			 */
			CHECK(!ioctl(fd, cmd, bsp) && !bsp->index && !bsp->weight);
			CHECK(bsp->layers[0][0].prefix[0] == initial_ovl);
			old->mode_idx[0] = 3;
			CHECK(ioctl(fd, LAYERS, old) < 0 && errno == EINVAL);
			old->mode_idx[0] = 0;
			old->display = 3;
			CHECK(ioctl(fd, LAYERS, old) < 0 && errno == EINVAL);
			old->display = 0;
		}
		bsp->head[3] = bsp->tail[3] = -1;
		CHECK(!ioctl(fd, LAYERS, old));
		CHECK(!ioctl(fd, cmd, bsp));
		printf("HRT_PAIR:bits=%d case=%d layers=%d mode=%d indices=%u,%u weights=%u,%u\n",
		       BITS, iter, n, old->mode_idx[0], old->index, bsp->index,
		       old->weight, bsp->weight);
		CHECK(old->index == index + 1 && bsp->index == index + 2);
		index += 2;
		CHECK(old->mode_idx[0] == frames[iter].mode_idx);
		CHECK(old->weight && old->weight == bsp->weight);
		if (iter < 5)
			CHECK(old->weight == n * 400);
		CHECK(old->hrt_num == bsp->hrt_num);
		CHECK(!old->head[3] && !old->tail[3]);
		CHECK(bsp->head[3] == -1 && bsp->tail[3] == -1);
		CHECK(old->head[0] == bsp->head[0] && old->tail[0] == bsp->tail[0]);
		for (int j = 0; j < n; j++) {
			struct layer *l = &old->layers[0][j];
			struct bsp_layer *b = &bsp->layers[0][j];

			/* 6.12 returns the padded overlap width. Stock restores the
			 * destination before returning to HWC. Compare every field.
			 */
			if (iter == 2 || (iter == 11 && !j)) {
				CHECK(l->compress && l->width == 1080 && l->clip == 8);
				CHECK(b->prefix[5] == 1088);
				b->prefix[5] = l->width;
			}
			CHECK(!memcmp(l, b->prefix, sizeof(b->prefix)));
			if (iter < 5)
				CHECK(l->ovl == j);
			CHECK(l->compress == b->compress && l->secure == b->secure);
		}
	}
	printf("HRT_MATCH:bits=%d\n", BITS);
}

static void edge(int fd, uint32_t cmd)
{
	int ret = ioctl(fd, 0xc0046457, &cmd);

	if (ret)
		printf("DRM_FAIL:%s=%u ret=%d\n", __func__, cmd, ret);
	CHECK(!ret);
}

static void set_brightness(int level)
{
	int fd = open("/sys/class/leds/lcd-backlight/brightness", O_WRONLY);
	char buf[12];
	int n = itoa_r(level, buf);

	CHECK(fd >= 0 && write(fd, buf, n) == n && !close(fd));
}

static void check_duty(int level)
{
	int actual = -1;
	char buf[512];

	for (int i = 0; i < 100; i++) {
		int fd = open("/sys/kernel/debug/pwm", O_RDONLY);
		int n = read(fd, buf, sizeof(buf) - 1);

		CHECK(fd >= 0 && n > 0 && !close(fd));
		buf[n] = 0;
		for (int j = 0; j + 6 < n; j++)
			if (!memcmp(&buf[j], "duty: ", 6))
				actual = atoi(&buf[j + 6]);
		if (actual == level * 39385 / 4095)
			break;
		usleep(5000);
	}
	printf("PQ_PWM:bits=%d level=%d ns=%d\n", BITS, level, actual);
	CHECK(actual == level * 39385 / 4095);
}

static void collect(int fd, int expected)
{
	uint32_t *h = guarded(720), level = 0;

	memset(h, 0xff, 720);
	edge(fd, 5);
	CHECK(!ioctl(fd, 0xc2d06471, h) && !ioctl(fd, 0xc0046462, &level));
	CHECK(h[1] == expected && level == expected && h[2] == 77);
	if (expected == 0 || expected == 4095 || expected == 1638)
		CHECK(h[0] & 1);
	CHECK(h[72] == ~0U && h[73] == ~0U && h[176] == 1080 && h[177] == 2460 && h[178] == 1);
	for (int i = 0; i < 33; i++)
		CHECK(h[4 + i] == 520 + i && h[78 + i] == 901 + i && !h[37 + i] && !h[111 + i]);
}

static void picture_color(int fd, uint32_t *prop, int relay)
{
	uint32_t *data = guarded(8196);
	uint32_t *param = guarded(288);
	uint32_t win[] = {1, 10, 12, 720, 900}, mode[] = {0, 2};
	uint32_t on = 1, off = 0, unlock = 2;

	CHECK(!ioctl(fd, 0xf4e06465, guarded(13536)));
	CHECK(!ioctl(fd, 0xc5e06466, guarded(1504)));
	CHECK(!ioctl(fd, 0xc0046467, &on) && !ioctl(fd, 0xc0046467, &unlock));
	CHECK(!ioctl(fd, 0xc014646b, win));
	CHECK(!ioctl(fd, 0xc0086483, mode));
	for (int i = 0; i < 512; i++)
		data[i + 1] = i;
	CHECK(!ioctl(fd, 0xc8046463, data));
	edge(fd, 12);
	for (int seed = 13; seed <= 14; seed++) {
		for (int i = 0; i < 1024; i++) {
			data[1 + i] = (i + seed) | ((2 * i + seed) << 12);
			data[1025 + i] = i + seed * 2;
		}
		if (BITS == 32 && seed == 13) {
			edge(fd, 34);
			CHECK(ioctl(fd, 0xe004645d, data) < 0 && errno == ENOMEM);
		}
		if (seed == 14) {
			edge(fd, 20);
			CHECK(ioctl(fd, 0xe004645d, data) < 0 && errno == EIO);
			edge(fd, 21);
			edge(fd, 17);
			CHECK(ioctl(fd, 0xe004645d, data) < 0 && errno == EIO);
			edge(fd, 21);
		}
		CHECK(!ioctl(fd, 0xe004645d, data));
		edge(fd, seed);
	}
	/* Simulate another frame still owning the explicit bank flip. */
	edge(fd, 31);
	CHECK(ioctl(fd, 0xe004645d, data) < 0 && errno == ETIMEDOUT);
	edge(fd, 32);
	edge(fd, 30);
	CHECK(ioctl(fd, 0xc0086483, mode) < 0 && errno == ENOMEM);
	edge(fd, 30);
	CHECK(ioctl(fd, 0xc004646a, &on) < 0 && errno == ENOMEM);
	edge(fd, 17);
	CHECK(ioctl(fd, 0xc0046489, &on) < 0 && errno == EIO);
	edge(fd, 33);
	for (int i = 0; i <= 4; i++)
		prop[i] = 1;
	edge(fd, 17);
	CHECK(ioctl(fd, 0xc080645f, prop) < 0 && errno == EIO);
	edge(fd, 33);
	CHECK(!ioctl(fd, 0xc004646a, &on) && !ioctl(fd, 0xc0046489, &on));
	CHECK(!ioctl(fd, 0xc080645f, prop));
	edge(fd, 15);
	CHECK(!ioctl(fd, 0xc004646a, &off) && !ioctl(fd, 0xc0046489, &off));
	edge(fd, 15);
	memset(prop, 0, 128);
	edge(fd, 17);
	CHECK(ioctl(fd, 0xc080645f, prop) < 0 && errno == EIO);
	edge(fd, 15);
	CHECK(!ioctl(fd, 0xc080645f, prop));
	edge(fd, 16);
	edge(fd, 33);
	printf("PQ_RECOVERED:bits=%d timeout=1 alloc=2 relay=3\n", BITS);
	edge(fd, 41);
	if (relay) {
		/* The legacy service can still ask CCORR to own brightness after
		 * the kernel put all five engines into permanent relay mode.
		 */
		prop[7] = 1;
		CHECK(!ioctl(fd, 0xc080645f, prop));
		set_brightness(824);
		check_duty(824);
		set_brightness(3188);
		check_duty(3188);
		edge(fd, 26);
		check_duty(1638);
		edge(fd, 27);
		check_duty(3188);
		set_brightness(0);
		check_duty(0);
		set_brightness(1638);
		check_duty(1638);
		prop[7] = 0;
		CHECK(!ioctl(fd, 0xc080645f, prop));
	}
	for (int i = 0; i <= 4; i++)
		prop[i] = 1;
	CHECK(!ioctl(fd, 0xc080645f, prop));
	edge(fd, 15);
	memset(prop, 0, 128);
	CHECK(!ioctl(fd, 0xc080645f, prop));
	edge(fd, 42);
	prop[8] = prop[9] = 1;
	CHECK(!ioctl(fd, 0xc080645f, prop));
	edge(fd, 19);
	param[63] = 1638;
	param[67] = 4096;
	param[68] = 6144;
	param[69] = 8192;
	for (int i = 0; i < 2; i++) {
		CHECK(!ioctl(fd, 0xc1206472, param));
		edge(fd, 35);
	}
	param[67] = 1024;
	CHECK(!ioctl(fd, 0xc1206472, param));
	edge(fd, 36);
	edge(fd, 37);
	edge(fd, 38);
	edge(fd, 39);
	param[67] = param[68] = param[69] = 0;
	CHECK(!ioctl(fd, 0xc1206472, param));
	edge(fd, 14);
	param[67] = 4096;
	param[68] = 6144;
	param[69] = 8192;
	CHECK(!ioctl(fd, 0xc1206472, param));
	edge(fd, 35);
	prop[8] = prop[9] = 0;
	CHECK(!ioctl(fd, 0xc080645f, prop));
	CHECK(!ioctl(fd, 0xc1206472, param));
	edge(fd, 14);
	printf("PQ_GAMMA:bits=%d rgb=1024 bypass=1 resume=2\n", BITS);
	edge(fd, 17);
	CHECK(ioctl(fd, 0xc0086483, mode) < 0 && errno == EIO);
	CHECK(!ioctl(fd, 0xc0086483, mode));
}

static void panel_led(int fd)
{
	uint32_t *param = guarded(288);

	/* Boot PWM must survive early lifting of a thermal cap and accept
	 * an initial OFF even if the DSI encoder appeared after LED probe.
	 */
	check_duty(1638);
	edge(fd, 28);
	check_duty(1638);
	edge(fd, 27);
	check_duty(1638);
	edge(fd, 23);
	edge(fd, 1);
	set_brightness(0);
	check_duty(0);
	param[63] = 2100;
	CHECK(!ioctl(fd, 0xc1206472, param));
	check_duty(0);
	set_brightness(1638);
	check_duty(1638);
	edge(fd, 29);
}

static void picture(int fd, int led_test, int relay)
{
	uint32_t *prop = guarded(128), *init = guarded(292), *param = guarded(288);
	uint32_t *coef = guarded(60), *size = guarded(12), caps[] = {13, 1, 1};
	uint32_t on = 1, off = 0;

	if (BITS == 32) {
		/* Registration applies the DT default directly. The HAL has not
		 * requested a level or delegated control to AAL yet.
		 */
		check_duty(1638);
		edge(fd, 1);
		param[63] = 1120;
		CHECK(!ioctl(fd, 0xc1206472, param));
		check_duty(1638);
		set_brightness(1);
		check_duty(led_test ? 2 : 1);
		set_brightness(0);
		check_duty(0);
		CHECK(!ioctl(fd, 0xc1206472, param));
		check_duty(0);
	}
	edge(fd, 0);
	CHECK(ioctl(fd, 0xc00c6475, size) < 0 && errno == EAGAIN);
	set_brightness(1228);
	check_duty(1228);
	edge(fd, 1);
	CHECK(!ioctl(fd, 0xc00c6475, size) && size[0] == 1080 && size[1] == 2460 && !size[2]);
	if (BITS == 32) {
		/* First client starts before the PQ service, second runs after a restart. */
		set_brightness(1274);
		check_duty(1274);
	}
	edge(fd, 2);
	CHECK(ioctl(fd, 0xc1246470, init) < 0 && errno == EAGAIN);
	CHECK(ioctl(fd, 0xc080645f, prop) < 0 && errno == EAGAIN);
	CHECK(ioctl(fd, 0xc004646a, &on) < 0 && errno == EAGAIN);
	CHECK(ioctl(fd, 0xc014646b, guarded(20)) < 0 && errno == EAGAIN);
	edge(fd, 3);
	CHECK(!ioctl(fd, 0xc080645f, prop));
	edge(fd, 10);
	init[0] = 1;
	init[33] = 191;
	CHECK(!ioctl(fd, 0xc1246470, init));
	CHECK(!ioctl(fd, 0xc0086474, guarded(8)));
	edge(fd, 4);
	CHECK(!ioctl(fd, 0xc0046473, &on) && !ioctl(fd, 0xc0046461, &on));
	CHECK(!ioctl(fd, 0xc0016498, &off));
	set_brightness(3071);
	collect(fd, 3071);
	param[28] = 432;
	param[29] = 851;
	param[62] = 191;
	param[63] = 2559;
	param[66] = 33;
	CHECK(!ioctl(fd, 0xc1206472, param));
	check_duty(2559);
	edge(fd, 6);
	set_brightness(0);
	check_duty(0);
	collect(fd, 0);
	param[63] = 0;
	CHECK(!ioctl(fd, 0xc1206472, param));
	edge(fd, 7);
	set_brightness(4095);
	collect(fd, 4095);
	param[63] = 4095;
	param[66] = 17;
	CHECK(!ioctl(fd, 0xc1206472, param));
	check_duty(4095);
	prop[7] = 1;
	CHECK(!ioctl(fd, 0xc080645f, prop));
	edge(fd, 11);
	coef[1] = coef[5] = coef[9] = 2048;
	for (int linear = 0; linear <= 1; linear++) {
		caps[2] = linear;
		CHECK(!ioctl(fd, 0xc00c6495, caps));
		CHECK(!ioctl(fd, 0xc03c6460, coef) && !coef[0]);
		edge(fd, 8 + linear);
	}
	printf("PQ_CCORR:bits=%d resume=2 linear_preserved=1\n", BITS);
	param[63] = 1400;
	param[64] = 1;
	CHECK(!ioctl(fd, 0xc1206472, param));
	check_duty(4095);
	coef[13] = 1400;
	coef[14] = 1;
	CHECK(!ioctl(fd, 0xc03c6460, coef));
	check_duty(1400);
	coef[13] = 1329;
	CHECK(!ioctl(fd, 0xc03c6460, coef));
	check_duty(1329);
	param[64] = 0;
	CHECK(!ioctl(fd, 0xc1206472, param));
	check_duty(1400);
	param[63] = 1723;
	CHECK(!ioctl(fd, 0xc1206472, param));
	check_duty(1723);
	/* The service may release the CCORR property before posting the next
	 * AAL frame. Hardware and AAL's previous frame then disagree.
	 */
	coef[13] = 1100;
	CHECK(!ioctl(fd, 0xc03c6460, coef));
	check_duty(1100);
	prop[7] = 0;
	CHECK(!ioctl(fd, 0xc080645f, prop));
	CHECK(!ioctl(fd, 0xc1206472, param));
	check_duty(1723);
	prop[7] = 1;
	CHECK(!ioctl(fd, 0xc080645f, prop));
	set_brightness(0);
	check_duty(0);
	CHECK(!ioctl(fd, 0xc03c6460, coef));
	check_duty(0);
	CHECK(!ioctl(fd, 0xc1206472, param));
	check_duty(0);
	collect(fd, 0);
	edge(fd, 2);
	CHECK(ioctl(fd, 0xc03c6460, coef) < 0 && errno == EAGAIN);
	CHECK(ioctl(fd, 0xc1206472, param) < 0 && errno == EAGAIN);
	edge(fd, 3);
	prop[7] = 0;
	CHECK(!ioctl(fd, 0xc080645f, prop));
	CHECK(!ioctl(fd, 0xc0046473, &off));
	set_brightness(1638);
	collect(fd, 1638);
	param[63] = 1638;
	CHECK(!ioctl(fd, 0xc1206472, param));
	check_duty(1638);
	if (led_test) {
		edge(fd, 24);
		check_duty(0);
		CHECK(!ioctl(fd, 0xc1206472, param));
		check_duty(0);
		edge(fd, 25);
		check_duty(1638);
		param[63] = 2123;
		CHECK(!ioctl(fd, 0xc1206472, param));
		check_duty(2123);
		edge(fd, 26);
		check_duty(1638);
		edge(fd, 27);
		check_duty(2123);
		/* The HAL level stays nonzero. Even a new AAL frame must obey
		 * a zero thermal cap until the cap is lifted.
		 */
		edge(fd, 40);
		check_duty(0);
		param[63] = 1;
		CHECK(!ioctl(fd, 0xc1206472, param));
		check_duty(0);
		edge(fd, 27);
		check_duty(2);
		param[63] = 1638;
		set_brightness(0);
		check_duty(0);
		edge(fd, 23);
		set_brightness(1638);
		check_duty(1638);
		/* Consume the forced update from the last wake before EVENTCTL(0). */
		collect(fd, 1638);
		edge(fd, 29);
	}
	picture_color(fd, prop, relay);
	CHECK(!ioctl(fd, 0xc0046473, &off) && !ioctl(fd, 0xc0046461, &off));
	edge(fd, 18);
	printf("PQ_PATH:bits=%d routes=21 hist=%d\n", BITS, led_test ? 6 : 5);
}

int main(int argc, char **argv)
{
	int fd = open("/dev/card0", O_RDWR);
	int render;

	CHECK(fd >= 0);
	if (argc == 2 && !strcmp(argv[1], "disconnect")) {
		edge(fd, 22);
		CHECK(!close(fd));
		return 0;
	}
	if (argc == 2 && !strcmp(argv[1], "panel-led")) {
		panel_led(fd);
		CHECK(!close(fd));
		return 0;
	}
	if (argc == 2 && (!strcmp(argv[1], "picture") || !strcmp(argv[1], "picture-led") ||
			  !strcmp(argv[1], "picture-relay"))) {
		picture(fd, strcmp(argv[1], "picture") != 0, !strcmp(argv[1], "picture-relay"));
		CHECK(!close(fd));
		return 0;
	}
	if (argc == 2 && !strcmp(argv[1], "replay")) {
		replay(fd);
		CHECK(!close(fd));
		return 0;
	}
	render = open("/dev/renderD128", O_RDWR);
	CHECK(render >= 0);
	CHECK(!permissions(fd));
	CHECK(!layers(fd));
	boot_frame(fd);
	CHECK(!panel_info(fd, render));
	CHECK(!unchanged(fd));
	pq(fd, render);
	CHECK(!close(render) && !close(fd));
	return 0;
}
