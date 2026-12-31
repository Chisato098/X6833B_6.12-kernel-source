// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the stock HWC atomic ABI on a QEMU KMS node, without libdrm. */
#include <nolibc.h>
#include <drm/drm_fourcc.h>

#define CHECK(x) do { if (!(x)) fail(__LINE__); } while (0)
#define PTR(p) ((uint64_t)(uintptr_t)(p))
#define BITS ((int)sizeof(void *) * 8)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define PREMULT 0x0a00000000000001ULL
#define ENABLE "PLANE_PROP_ALPHA_CON"
#define ALPHA "PLANE_PROP_PLANE_ALPHA"
#define CONSTANT (1U << 28)
#define AEN (1U << 8)
#define WIDTH 1080
#define HEIGHT 2460

static int fd;
static uint32_t crtc;
static struct drm_mode_create_dumb buffer = { .width = WIDTH, .height = HEIGHT, .bpp = 32 };

static void fail(int line)
{
	printf("DRM_FAIL:bits=%d line=%d errno=%d\n", BITS, line, errno);
	exit(1);
}

struct object {
	uint32_t id, count;
	uint32_t prop[96];
	uint64_t value[96];
	char name[96][DRM_PROP_NAME_LEN];
};

static struct object display, layers[2];

static void read_props(struct object *o, uint32_t id, uint32_t type)
{
	struct drm_mode_obj_get_properties q = {
		.obj_id = id, .obj_type = type, .count_props = ARRAY_SIZE(o->prop),
		.props_ptr = PTR(o->prop), .prop_values_ptr = PTR(o->value),
	};

	CHECK(!ioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &q));
	CHECK(q.count_props && q.count_props <= ARRAY_SIZE(o->prop));
	o->id = id;
	o->count = q.count_props;
	for (int i = 0; i < o->count; i++) {
		struct drm_mode_get_property p = { .prop_id = o->prop[i] };

		CHECK(!ioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &p));
		memcpy(o->name[i], p.name, sizeof(p.name));
	}
}

static int find(const struct object *o, const char *name)
{
	for (int i = 0; i < o->count; i++)
		if (!strcmp(o->name[i], name))
			return i;
	return -1;
}

static uint32_t property(const struct object *o, const char *name)
{
	int i = find(o, name);

	if (i < 0)
		printf("missing %s\n", name);
	CHECK(i >= 0);
	return o->prop[i];
}

static uint64_t get(const struct object *o, const char *name)
{
	int i = find(o, name);

	CHECK(i >= 0);
	return o->value[i];
}

static void check_range(const struct object *o, const char *name, uint32_t max)
{
	uint64_t values[2];
	struct drm_mode_get_property p = {
		.prop_id = property(o, name), .count_values = 2, .values_ptr = PTR(values),
	};

	CHECK(!ioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &p));
	CHECK(p.flags == (DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_RANGE));
	CHECK(p.count_values == 2 && !values[0] && values[1] == max);
	CHECK(get(o, name) == max);
}

static void check_formats(const struct object *o)
{
	uint64_t bytes[128];
	struct drm_mode_get_blob blob = { .blob_id = get(o, "IN_FORMATS") };
	struct drm_format_modifier_blob *info = (void *)bytes;
	struct drm_format_modifier *mod;

	CHECK(!ioctl(fd, DRM_IOCTL_MODE_GETPROPBLOB, &blob));
	CHECK(blob.length <= sizeof(bytes) && blob.length >= sizeof(*info) + sizeof(*mod));
	blob.data = PTR(bytes);
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_GETPROPBLOB, &blob) && blob.length <= sizeof(bytes));
	CHECK(info->count_modifiers == 1 && info->modifiers_offset <= blob.length - sizeof(*mod));
	mod = (void *)((uint8_t *)info + info->modifiers_offset);
	CHECK(mod->modifier == DRM_FORMAT_MOD_LINEAR && !mod->offset && info->count_formats == 24);
	CHECK(mod->formats == (1ULL << info->count_formats) - 1);
}

struct request {
	uint32_t n, obj[3], count[3], index, prop[64];
	uint64_t value[64];
};

static void add(struct request *r, const struct object *o, const char *name, uint64_t value)
{
	if (!r->n || r->obj[r->n - 1] != o->id) {
		CHECK(r->n < ARRAY_SIZE(r->obj));
		r->obj[r->n++] = o->id;
	}
	CHECK(r->index < ARRAY_SIZE(r->prop));
	r->prop[r->index] = property(o, name);
	r->value[r->index++] = value;
	r->count[r->n - 1]++;
}

static int commit(struct request *r, uint32_t flags)
{
	struct drm_mode_atomic req = {
		.flags = flags, .count_objs = r->n, .objs_ptr = PTR(r->obj),
		.count_props_ptr = PTR(r->count), .props_ptr = PTR(r->prop),
		.prop_values_ptr = PTR(r->value),
	};

	return ioctl(fd, DRM_IOCTL_MODE_ATOMIC, &req);
}

static void bind_layer(struct request *r, int layer, uint32_t fb)
{
	struct object *o = &layers[layer];

	add(r, o, "FB_ID", fb);
	add(r, o, "CRTC_ID", fb ? crtc : 0);
	if (!fb)
		return;
	add(r, o, "SRC_X", 0);
	add(r, o, "SRC_Y", 0);
	add(r, o, "SRC_W", WIDTH << 16);
	add(r, o, "SRC_H", HEIGHT << 16);
	add(r, o, "CRTC_X", 0);
	add(r, o, "CRTC_Y", 0);
	add(r, o, "CRTC_W", WIDTH);
	add(r, o, "CRTC_H", HEIGHT);
	add(r, o, "DATASPACE", 0);
	add(r, o, "VPITCH", HEIGHT);
	add(r, o, "COMPRESS", 0);
}

static int create_fb(uint32_t format, uint64_t modifier, uint32_t *id)
{
	struct drm_mode_fb_cmd2 fb = {
		.width = WIDTH, .height = HEIGHT, .pixel_format = format,
		.flags = DRM_MODE_FB_MODIFIERS, .handles = { buffer.handle },
		.pitches = { buffer.pitch }, .modifier = { modifier },
	};

	int ret = ioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb);

	*id = fb.fb_id;
	return ret;
}

static uint32_t framebuffer(uint32_t format, uint64_t modifier)
{
	uint32_t id;

	CHECK(!create_fb(format, modifier, &id) && id);
	return id;
}

static uint32_t reg(uint32_t offset)
{
	CHECK(!ioctl(fd, 0xc0046457U, &offset));
	return offset;
}

static void discover(void)
{
	static const char * const props[] = {
		"OVERLAP_LAYER_NUM", "LAYERING_IDX", "PRESENT_FENCE", "SF_PRESENT_FENCE",
		"DOZE_ACTIVE", "OUTPUT_ENABLE", "OUTPUT_BUFF_IDX", "OUTPUT_X", "OUTPUT_Y",
		"OUTPUT_WIDTH", "OUTPUT_HEIGHT", "OUTPUT_FB_ID", "INTF_BUFF_IDX",
		"DISP_MODE_IDX", "HBM_ENABLE", "COLOR_TRANSFORM", "USER_SCEN", "HDR_ENABLE",
		"MSYNC2_0_ENABLE", "OVL_DSI_SEQ",
	};
	struct drm_set_client_cap cap = { .capability = DRM_CLIENT_CAP_ATOMIC, .value = 1 };
	struct drm_mode_card_res res = { .crtc_id_ptr = PTR(&crtc), .count_crtcs = 1 };
	uint32_t ids[2];
	struct drm_mode_get_plane_res pr = { .plane_id_ptr = PTR(ids), .count_planes = 2 };

	CHECK(!ioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap));
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) && res.count_crtcs == 1 && crtc);
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) && pr.count_planes == 2);
	read_props(&display, crtc, DRM_MODE_OBJECT_CRTC);
	for (int i = 0; i < ARRAY_SIZE(props); i++)
		CHECK(property(&display, props[i]));
	for (int i = 0; i < 2; i++)
		read_props(&layers[i], ids[i], DRM_MODE_OBJECT_PLANE);
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &buffer));
}

static void baseline(uint32_t fg)
{
	struct request next = {};

	bind_layer(&next, 1, fg);
	CHECK(commit(&next, DRM_MODE_ATOMIC_TEST_ONLY) == -1 && errno == EINVAL);
	CHECK(find(&layers[1], ENABLE) < 0);
	CHECK(find(&layers[1], ALPHA) < 0);
	CHECK(commit(&next, 0) == -1 && errno == EINVAL);
	CHECK(reg(0x2c) == 3 && reg(0x50) == 0x01002180 && !(reg(0x64) & CONSTANT));
	printf("KMS_BASELINE:bits=%d linear=ok legacy_alpha=missing premult=EINVAL\n", BITS);
}

static void reject(uint32_t fb, int alpha, int enable)
{
	struct request bad = {};

	bind_layer(&bad, 1, fb);
	if (alpha >= 0)
		add(&bad, &layers[1], ALPHA, alpha);
	if (enable >= 0)
		add(&bad, &layers[1], ENABLE, enable);
	CHECK(commit(&bad, DRM_MODE_ATOMIC_TEST_ONLY) == -1 && errno == EINVAL);
	CHECK(commit(&bad, 0) == -1 && errno == EINVAL);
	CHECK(reg(0x2c) == 3 && reg(0x50) == 0x01002180);
}

static void negative(uint32_t fg)
{
	static const uint64_t unknown[] = { 1, PREMULT - 1, PREMULT + 3, PREMULT | (1ULL << 56) };
	uint32_t id;

	reject(fg, -1, -1);
	reject(fg, 256, 1);
	reject(fg, 255, 2);
	for (int i = 0; i < ARRAY_SIZE(unknown); i++) {
		id = framebuffer(DRM_FORMAT_ABGR8888, unknown[i]);
		reject(id, 255, 1);
		CHECK(!ioctl(fd, DRM_IOCTL_MODE_RMFB, &id));
	}
	/* An ordinary dumb buffer must remain unprotected. */
	CHECK(create_fb(DRM_FORMAT_ABGR8888, PREMULT + 1, &id) == -1 && errno == EINVAL);
	CHECK(create_fb(DRM_FORMAT_ABGR8888, PREMULT + 2, &id) == -1 && errno == EINVAL);
	printf("KMS_REJECT:bits=%d ranges=2 modifiers=5 protected=2\n", BITS);
}

static void fade(uint32_t bg, uint32_t fg)
{
	struct request pair = {}, update = {};
	struct object *top = &layers[1];

	add(&pair, &display, "LAYERING_IDX", 2);
	add(&pair, &display, "OVL_DSI_SEQ", 7);
	bind_layer(&pair, 0, bg);
	add(&pair, &layers[0], ALPHA, 255);
	add(&pair, &layers[0], ENABLE, 1);
	bind_layer(&pair, 1, fg);
	add(&pair, top, ALPHA, 0);
	add(&pair, top, ENABLE, 1);
	CHECK(!commit(&pair, DRM_MODE_ATOMIC_TEST_ONLY));
	CHECK(reg(0x50) == 0x01002180 && !commit(&pair, 0));
	CHECK(reg(0x30) == 0x010020ff && reg(0x44) == buffer.pitch);
	CHECK(reg(0x50) == 0x02803100 && reg(0x64) == buffer.pitch);
	read_props(&display, crtc, DRM_MODE_OBJECT_CRTC);
	CHECK(get(&display, "LAYERING_IDX") == 2 && get(&display, "OVL_DSI_SEQ") == 7);
	add(&update, top, ALPHA, 0);
	for (int i = 0; i < 256; i++) {
		update.value[0] = i;
		CHECK(!commit(&update, 0));
		CHECK(reg(0x50) == (0x02803100U | i) && reg(0x64) == buffer.pitch);
		CHECK(reg(0x30) == 0x010020ff && reg(0x2c) == 3);
		if (!(i % 17)) {
			read_props(top, top->id, DRM_MODE_OBJECT_PLANE);
			CHECK(get(top, ALPHA) == i && get(top, ENABLE) == 1);
			CHECK(get(top, "alpha") == i * 257);
		}
	}
	update = (struct request){};
	add(&update, top, ENABLE, 0);
	CHECK(!commit(&update, 0) && reg(0x50) == 0x028030ff);
	update = (struct request){};
	add(&update, top, "CRTC_X", 0);
	CHECK(!commit(&update, 0) && reg(0x50) == 0x028030ff);
	read_props(top, top->id, DRM_MODE_OBJECT_PLANE);
	CHECK(!get(top, ENABLE) && get(top, ALPHA) == 255);
	printf("KMS_FADE:bits=%d levels=256 readbacks=16 layers=2 retained=1\n", BITS);
}

static void channels(uint32_t linear)
{
	/* 5.10 MT6789 OVL_L_CON before AEN and the low eight alpha bits. */
	static const struct {
		uint32_t format, con;
		int opaque_x;
	} cases[] = {
		{ DRM_FORMAT_RGBA8888, 0x00803000, 0 }, { DRM_FORMAT_RGBX8888, 0x00803000, 1 },
		{ DRM_FORMAT_BGRA8888, 0x01803000, 0 }, { DRM_FORMAT_BGRX8888, 0x01803000, 1 },
		{ DRM_FORMAT_ABGR8888, 0x02803000, 0 }, { DRM_FORMAT_XBGR8888, 0x02803000, 1 },
		{ DRM_FORMAT_ARGB8888, 0x03803000, 0 }, { DRM_FORMAT_XRGB8888, 0x03803000, 1 },
		{ DRM_FORMAT_ABGR2101010, 0x02803000, 0 },
	};
	struct object *p = &layers[1];
	struct request dim = {}, native = {};
	uint32_t old = 0, fill;

	for (int i = 0; i < ARRAY_SIZE(cases); i++) {
		uint32_t fb = framebuffer(cases[i].format, PREMULT);
		struct request r = {};

		bind_layer(&r, 1, fb);
		add(&r, p, ENABLE, 1);
		add(&r, p, ALPHA, 255);
		CHECK(!commit(&r, 0));
		CHECK(reg(0x50) == (cases[i].con | 255 | (!cases[i].opaque_x * AEN)));
		CHECK(reg(0x64) == buffer.pitch);
		r.value[r.index - 1] = 127;
		CHECK(!commit(&r, 0) && reg(0x50) == (cases[i].con | AEN | 127));
		if (old)
			CHECK(!ioctl(fd, DRM_IOCTL_MODE_RMFB, &old));
		old = fb;
	}
	fill = framebuffer(DRM_FORMAT_C8, 0);
	bind_layer(&dim, 1, fill);
	add(&dim, p, "DIM_COLOR", 0xff102030);
	add(&dim, p, ALPHA, 33);
	add(&dim, p, ENABLE, 1);
	CHECK(!commit(&dim, 0) && reg(0x50) == 0x10001121 && reg(0x260) == 0xff102030);
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_RMFB, &old));
	bind_layer(&native, 1, linear);
	add(&native, p, "alpha", 0x1212);
	add(&native, p, "pixel blend mode", 2);
	CHECK(!commit(&native, 0));
	CHECK(reg(0x50) == 0x01002112 && reg(0x64) == (buffer.pitch | CONSTANT));
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_RMFB, &fill));
	printf("KMS_COLORS:bits=%d formats=9 dim=1 native=1\n", BITS);
}

int main(int argc, char **argv)
{
	struct request start = {}, next = {}, stop = {};
	uint32_t bg, fg, linear;
	int before = argc == 2 && !strcmp(argv[1], "baseline");

	fd = open("/dev/card0", O_RDWR);
	CHECK(fd >= 0);
	discover();
	if (!before) {
		for (int i = 0; i < 2; i++) {
			check_range(&layers[i], ALPHA, 255);
			check_range(&layers[i], ENABLE, 1);
			check_formats(&layers[i]);
		}
		CHECK(property(&layers[0], ALPHA) == property(&layers[1], ALPHA));
		CHECK(property(&layers[0], ENABLE) == property(&layers[1], ENABLE));
	}
	bg = framebuffer(DRM_FORMAT_XBGR8888, 0);
	fg = framebuffer(DRM_FORMAT_ABGR8888, PREMULT);
	linear = framebuffer(DRM_FORMAT_ABGR8888, 0);
	bind_layer(&start, 0, bg);
	CHECK(!commit(&start, 0));
	CHECK(reg(0x2c) == 1 && reg(0x38) == ((HEIGHT << 16) | WIDTH));
	bind_layer(&next, 1, linear);
	add(&next, &layers[1], "alpha", 0x8080);
	add(&next, &layers[1], "pixel blend mode", 1);
	CHECK(!commit(&next, DRM_MODE_ATOMIC_TEST_ONLY));
	CHECK(reg(0x2c) == 1 && !commit(&next, 0));
	CHECK(reg(0x2c) == 3 && reg(0x50) == 0x01002180 && !(reg(0x64) & CONSTANT));
	if (before) {
		baseline(fg);
	} else {
		negative(fg);
		fade(bg, fg);
		channels(linear);
	}
	bind_layer(&stop, 1, 0);
	add(&stop, &layers[1], "alpha", 65535);
	add(&stop, &layers[1], "pixel blend mode", 2);
	bind_layer(&stop, 0, 0);
	CHECK(!commit(&stop, 0));
	CHECK(!reg(0x2c));
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_RMFB, &fg));
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_RMFB, &linear));
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_RMFB, &bg));
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &buffer.handle));
	CHECK(!close(fd));
	return 0;
}
