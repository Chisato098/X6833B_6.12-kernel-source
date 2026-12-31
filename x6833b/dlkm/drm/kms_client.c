// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the stock HWC atomic ABI on a QEMU KMS node, without libdrm. */
#include <nolibc.h>
#include <drm/drm_fourcc.h>
#include "hwc_legacy.h"

#define CHECK(x) do { if (!(x)) fail(__LINE__); } while (0)
#define PTR(p) ((uint64_t)(uintptr_t)(p))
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

static struct object display, layers[15];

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

static void check_range(const struct object *o, const char *name, uint32_t max, uint32_t initial)
{
	uint64_t values[2];
	struct drm_mode_get_property p = {
		.prop_id = property(o, name), .count_values = 2, .values_ptr = PTR(values),
	};

	CHECK(!ioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &p));
	CHECK(p.flags == (DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_RANGE));
	CHECK(p.count_values == 2 && !values[0] && values[1] == max);
	CHECK(get(o, name) == initial);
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
	uint32_t n, obj[4], count[4], index, prop[80];
	uint64_t value[80];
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

static void place(struct request *r, int layer, uint32_t fb, const struct layer *l)
{
	struct object *o = &layers[layer];

	add(r, o, "FB_ID", fb);
	add(r, o, "CRTC_ID", fb ? crtc : 0);
	if (!fb)
		return;
	add(r, o, "SRC_X", l->sx << 16);
	add(r, o, "SRC_Y", l->sy << 16);
	add(r, o, "SRC_W", l->sw << 16);
	add(r, o, "SRC_H", l->sh << 16);
	add(r, o, "CRTC_X", l->x);
	add(r, o, "CRTC_Y", l->y);
	add(r, o, "CRTC_W", l->width);
	add(r, o, "CRTC_H", l->height);
	add(r, o, "DATASPACE", l->dataspace);
	add(r, o, "VPITCH", l->compress ? 2464 : HEIGHT);
	add(r, o, "COMPRESS", l->compress);
}

static void bind_layer(struct request *r, int layer, uint32_t fb)
{
	struct layer full = { .width = WIDTH, .height = HEIGHT, .sw = WIDTH, .sh = HEIGHT };

	place(r, layer, fb, &full);
}

static int create_fb_handle(uint32_t handle, uint32_t format, uint64_t modifier, uint32_t *id)
{
	struct drm_mode_fb_cmd2 fb = {
		.width = WIDTH, .height = HEIGHT, .pixel_format = format,
		.flags = DRM_MODE_FB_MODIFIERS, .handles = { handle },
		.pitches = { buffer.pitch }, .modifier = { modifier },
	};

	int ret = ioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb);

	*id = fb.fb_id;
	return ret;
}

static int create_fb(uint32_t format, uint64_t modifier, uint32_t *id)
{
	return create_fb_handle(buffer.handle, format, modifier, id);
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

static void expect_reg(uint32_t offset, uint32_t want, int line)
{
	uint32_t value = reg(offset);

	if (value != want) {
		printf("OVL offset=%x want=%x seen=%x\n", offset, want, value);
		fail(line);
	}
}

#define EXPECT(reg, want) expect_reg(reg, want, __LINE__)

static void check_panel(uint32_t connector)
{
	struct drm_mode_modeinfo modes[3];
	struct drm_mode_get_connector c = { .connector_id = connector };
	uint32_t caps[13] = {}, found = 0;

	CHECK(!ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c));
	CHECK(c.connector_type == DRM_MODE_CONNECTOR_DSI && c.count_encoders == 1);
	CHECK(c.count_modes == 3 && c.encoder_id && c.connection == 1);
	c.count_props = 0;
	c.count_encoders = 0;
	c.modes_ptr = PTR(modes);
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) && c.count_modes == 3);
	for (int i = 0; i < 3; i++) {
		CHECK(modes[i].hdisplay == WIDTH && modes[i].vdisplay == HEIGHT);
		CHECK(modes[i].htotal == 1248);
		if (modes[i].vtotal == 2534 && modes[i].clock == 379491)
			found |= 1;
		if (modes[i].vtotal == 3379 && modes[i].clock == 379529)
			found |= 2;
		if (modes[i].vtotal == 5068 && modes[i].clock == 379491)
			found |= 4;
	}
	CHECK(found == 7);
	CHECK(!ioctl(fd, 0xc0346448U, caps));
	CHECK(caps[0] == 0x6789 && caps[1] == 0x9047 && !caps[2]);
	CHECK(caps[3] == 1200 && caps[4] == 4096);
	printf("KMS_PANEL:bits=%d modes=3 planes=15 caps=0x9047\n", BITS);
}

static void discover(int before)
{
	static const char * const props[] = {
		"OVERLAP_LAYER_NUM", "LAYERING_IDX", "PRESENT_FENCE", "SF_PRESENT_FENCE",
		"DOZE_ACTIVE", "OUTPUT_ENABLE", "OUTPUT_BUFF_IDX", "OUTPUT_X", "OUTPUT_Y",
		"OUTPUT_WIDTH", "OUTPUT_HEIGHT", "OUTPUT_FB_ID", "INTF_BUFF_IDX",
		"DISP_MODE_IDX", "HBM_ENABLE", "COLOR_TRANSFORM", "USER_SCEN", "HDR_ENABLE",
		"MSYNC2_0_ENABLE", "OVL_DSI_SEQ",
	};
	struct drm_set_client_cap cap = { .capability = DRM_CLIENT_CAP_ATOMIC, .value = 1 };
	uint32_t ids[ARRAY_SIZE(layers)], connector;
	struct drm_mode_card_res res = { .crtc_id_ptr = PTR(&crtc), .count_crtcs = 1,
		.connector_id_ptr = PTR(&connector), .count_connectors = 1 };
	struct drm_mode_get_plane_res pr = {
		.plane_id_ptr = PTR(ids), .count_planes = ARRAY_SIZE(ids),
	};

	CHECK(!ioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap));
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) && res.count_crtcs == 1 && crtc);
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr));
	CHECK(pr.count_planes == (before ? 2 : ARRAY_SIZE(layers)));
	if (!before) {
		CHECK(res.count_connectors == 1 && res.count_encoders == 1);
		check_panel(connector);
	}
	read_props(&display, crtc, DRM_MODE_OBJECT_CRTC);
	for (int i = 0; i < ARRAY_SIZE(props); i++)
		CHECK(property(&display, props[i]));
	for (int i = 0; i < pr.count_planes; i++)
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
	CHECK(!get(&display, "LAYERING_IDX") && get(&display, "OVL_DSI_SEQ") == 7);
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

/* Stock still advances the input fence slot on a repeat, even though the
 * overlay is left alone. The next ordinary commit must program it again.
 */
static void repeat_frame(uint32_t other)
{
	struct object *top = &layers[1];
	struct request repeat = {}, normal = {};
	uint32_t last = reg(0x2004);
	uint32_t before = reg(0x50);

	CHECK(last < ~0U - 1 && before == 0x028030ff);
	add(&repeat, &display, "SKIP_CONFIG", ~0U);
	add(&repeat, top, "NEXT_BUFF_IDX", last + 1);
	add(&repeat, top, ALPHA, 33);
	CHECK(!commit(&repeat, DRM_MODE_ATOMIC_TEST_ONLY));
	read_props(&display, crtc, DRM_MODE_OBJECT_CRTC);
	CHECK(!get(&display, "SKIP_CONFIG") && reg(0x2004) == last && reg(0x50) == before);
	CHECK(!commit(&repeat, 0));
	read_props(&display, crtc, DRM_MODE_OBJECT_CRTC);
	read_props(top, top->id, DRM_MODE_OBJECT_PLANE);
	CHECK(get(&display, "SKIP_CONFIG") == ~0U && get(top, ALPHA) == 33);
	CHECK(reg(0x2004) == last + 1 && reg(0x50) == before && reg(0x2c) == 3);
	for (int i = 0; i < 5; i++) {
		struct request invalid = {};

		add(&invalid, &display, "SKIP_CONFIG", !i ? 1ULL << 32 : 1);
		switch (i) {
		case 1: add(&invalid, &display, "DOZE_ACTIVE", 1); break;
		case 2: add(&invalid, &display, "ACTIVE", 0); break;
		case 3: add(&invalid, &display, "DISP_MODE_IDX", 1); break;
		case 4: bind_layer(&invalid, 1, other); break;
		}
		CHECK(commit(&invalid, DRM_MODE_ATOMIC_ALLOW_MODESET) == -1 && errno == EINVAL);
		read_props(&display, crtc, DRM_MODE_OBJECT_CRTC);
		CHECK(get(&display, "SKIP_CONFIG") == ~0U && get(&display, "ACTIVE"));
		CHECK(reg(0x2004) == last + 1 && reg(0x50) == before);
	}
	add(&normal, top, "CRTC_X", 0);
	CHECK(!commit(&normal, 0));
	read_props(&display, crtc, DRM_MODE_OBJECT_CRTC);
	CHECK(!get(&display, "SKIP_CONFIG") && reg(0x50) == 0x02803021);
	printf("KMS_REPEAT:bits=%d range=32 test_only=1 fence=1 rollback=5 restored=1\n", BITS);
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

static void check_fb(uint32_t id, uint64_t modifier)
{
	struct drm_mode_fb_cmd2 fb = { .fb_id = id };
	struct drm_gem_close put = {};

	CHECK(!ioctl(fd, DRM_IOCTL_MODE_GETFB2, &fb));
	CHECK(fb.modifier[0] == modifier && fb.flags == DRM_MODE_FB_MODIFIERS);
	CHECK(fb.handles[0] && !fb.modifier[1] && fb.pitches[0] == buffer.pitch);
	put.handle = fb.handles[0];
	CHECK(!ioctl(fd, DRM_IOCTL_GEM_CLOSE, &put));
}

/* MT6789 AFBC 1.2: 34 columns, 308 rows, header aligned to 1 KiB.
 * The cropped region starts at (35,13); select the second half of tile 35.
 */
static void check_afbc(uint32_t base, uint32_t layer, int ext)
{
	uint32_t addr = base + (ext ? 0xfb0 : 0xf40 + layer * 0x20);
	uint32_t header = ext ? 0xfd0 : addr + 4;
	uint32_t con = base + (ext ? 0x330 : 0x30 + layer * 0x20);
	uint32_t start = 0x10000000, tile = ext ? 35 : 0;

	EXPECT(addr, start + 164 * 1024 + tile * 1024);
	EXPECT(header, start + tile * 16);
	EXPECT(header + 4, 34 * 16);
	EXPECT(con + 8, ext ? ((900 << 16) | 1056) : ((HEIGHT << 16) | 1088));
	EXPECT(con + 16, ext ? 0x110000 : 0x100000);
	EXPECT(con + 20, buffer.pitch * 8);
	EXPECT(con + 28, ext ? 0x03011d03 : 0x800);
}

static void route(uint32_t bg, uint32_t fg)
{
	static const unsigned int counts[] = { 3, 3, 3, 3, 2, 1, 3, 3 };
	static const unsigned int modes[] = { 0, 1, 2, 1, 2, 0, 2, 0 };
	static const unsigned int totals[] = { 2534, 3379, 5068 };
	/* Both timeline clients submitted four layering requests each. */
	uint32_t first = BITS == 32 ? 9 : ARRAY_SIZE(counts) + 9;
	uint32_t fences[3];

	for (int i = 0; i < 3; i++)
		fences[i] = reg(0x2000 + 4 * i);
	for (int frame = 0; frame < ARRAY_SIZE(counts); frame++) {
		struct drm_mode_crtc props = { .crtc_id = crtc };
		struct layer data[3] = {}, original[3];
		struct hwc_frame hrt = {
			.layers = { data }, .mode = { 1 }, .count = { counts[frame] },
			.mode_idx = { modes[frame] }, .list = frame & 1,
			.head = { -1, -1, -1 }, .tail = { -1, -1, -1 },
		};
		struct request r = {};
		uint32_t index = first + frame, n = counts[frame];
		uint32_t flags = DRM_MODE_ATOMIC_ALLOW_MODESET;
		int ext = frame == 1 || frame == 2;

		for (int i = 0; i < n; i++) {
			struct layer *l = &data[i];

			l->format = i ? DRM_FORMAT_ABGR8888 : DRM_FORMAT_XBGR8888;
			l->ext = -1;
			l->sw = l->width = WIDTH;
			l->sh = l->height = ext && i ? 896 : HEIGHT;
			l->compress = (i == 2 && frame <= 1) || (i == 1 && frame == 3) ||
				      (!i && frame == 5);
			if (ext && i == 2) {
				l->width = l->sw = 1024;
				l->y = 1400;
				l->sx = 35;
				l->sy = 13;
			}
		}
		memcpy(original, data, sizeof(original));
		CHECK(!ioctl(fd, LAYERS, &hrt));
		printf("Frame %d index=%u n=%u weight=%u flags=%x\n", frame, hrt.index, n,
		       hrt.weight, hrt.hrt_num);
		CHECK(hrt.index == index && hrt.weight == (n - ext) * 400);
		CHECK(hrt.head[0] == -1 && hrt.tail[0] == -1 && !hrt.head[3] && !hrt.tail[3]);
		add(&r, &display, "LAYERING_IDX", hrt.index);
		add(&r, &display, "OVERLAP_LAYER_NUM", hrt.hrt_num);
		add(&r, &display, "PRESENT_FENCE", 100 + index);
		add(&r, &display, "DISP_MODE_IDX", modes[frame]);
		add(&r, &display, "OVL_DSI_SEQ", index);
		for (int i = 0; i < n; i++) {
			uint32_t fence = index * 10 + i;
			const struct layer *in = &original[i], *out = &data[i];

			CHECK(out->x == in->x && out->y == in->y && out->width == in->width &&
			      out->height == in->height && out->compress == in->compress);
			CHECK(out->sx == in->sx && out->sy == in->sy && out->sw == in->sw &&
			      out->sh == in->sh && out->format == in->format);
			CHECK(out->clip == (in->compress ? (ext ? 0x0103030d : 8) : 0));
			CHECK(data[i].ovl == i && data[i].ext == (ext && i == 2 ? 1 : -1));
			place(&r, i, i ? fg : bg, &data[i]);
			if (i == 1 && frame == 6)
				fence = ~0U;
			if (i == 2 && frame == 7)
				fence = 1;
			add(&r, &layers[i], "NEXT_BUFF_IDX", fence);
			add(&r, &layers[i], ENABLE, 1);
			add(&r, &layers[i], ALPHA, i ? 100 * i + frame : 255);
			add(&r, &layers[i], "IS_MML", 0);
		}
		if (frame && n < counts[frame - 1])
			bind_layer(&r, n, 0);
		CHECK(!commit(&r, flags | DRM_MODE_ATOMIC_TEST_ONLY));
		for (int i = 0; i < 3; i++)
			EXPECT(0x2000 + 4 * i, fences[i]);
		CHECK(!commit(&r, flags));
		CHECK(!ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &props) && props.mode_valid);
		CHECK(props.mode.vtotal == totals[modes[frame]] && props.fb_id == bg);
		read_props(&display, crtc, DRM_MODE_OBJECT_CRTC);
		CHECK(get(&display, "LAYERING_IDX") == index);
		CHECK(get(&display, "PRESENT_FENCE") == 100 + index);
		CHECK(get(&display, "DISP_MODE_IDX") == modes[frame]);
		EXPECT(0x2c, n > 1 ? 3 : 1);
		EXPECT(0x102c, n == 3 && !ext ? 1 : 0);
		CHECK((reg(0x324) & 0x77) == (ext ? (frame == 1 ? 0x11 : 1) : 0));
		CHECK((reg(0x24) & 0x30) == (frame == 3 ? 0x20 : frame == 5 ? 0x10 : 0));
		CHECK((reg(0x1024) & 0xf0) == (!frame ? 0x10 : 0));
		EXPECT(0x30, 0x010020ff);
		if (n > 1)
			EXPECT(0x50, 0x02803100 + 100 + frame);
		if (n > 2)
			EXPECT(ext ? 0x330 : 0x1030, 0x02803100 + 200 + frame);
		if (ext) {
			CHECK((reg(0x324) >> 16 & 0xf) == 1);
			EXPECT(0x33c, 1400 << 16);
			if (frame == 2) {
				EXPECT(0xfb0, 0x10000000 + 13 * buffer.pitch + 35 * 4);
				EXPECT(0x344, buffer.pitch);
				EXPECT(0x338, (896 << 16) | 1024);
			}
		}
		if (!frame || frame == 1 || frame == 3 || frame == 5)
			check_afbc(!frame ? 0x1000 : 0, frame == 3, ext);
		for (int i = 0; i < 3; i++) {
			if (i < n && !(frame == 6 && i == 1) && !(frame == 7 && i == 2))
				fences[i] = index * 10 + i;
			EXPECT(0x2000 + 4 * i, fences[i]);
			EXPECT(0x2074 + 4 * i, i < n);
		}
		check_fb(bg, 0);
		check_fb(fg, PREMULT);
	}
	printf("KMS_ROUTE:bits=%d frames=8 afbc=4 ext=2 fences=24 modes=3\n", BITS);
}

/* Vendor 5.10 request layouts, identical on ARM32 and ARM64. The extra
 * SurfaceFlinger timeline is disabled by both device trees on this panel.
 */
struct session {
	uint32_t type, device, mode, id;
};

struct present {
	uint32_t crtc;
	int32_t fd;
	uint32_t index;
};

struct submit {
	uint32_t type, session, layer, enable, fb, index;
	int32_t fd;
	uint32_t interface_index;
	int32_t interface_fd, ion_fd;
};

struct transform {
	int32_t mode, matrix[16];
	uint8_t feature, pad[3];
};

static void invalid_transforms(void)
{
	uint8_t bytes[73] = {};

	for (int i = 0; i < 4; i++) {
		struct drm_mode_create_blob blob = { .data = PTR(bytes), .length = i ? 73 : 71 };
		struct drm_mode_destroy_blob destroy;
		struct request bad = {};

		if (i < 2)
			CHECK(!ioctl(fd, DRM_IOCTL_MODE_CREATEPROPBLOB, &blob));
		add(&bad, &display, "COLOR_TRANSFORM", i < 2 ? blob.blob_id :
		    (i == 2 ? ~0U : 1ULL << 32));
		CHECK(commit(&bad, DRM_MODE_ATOMIC_TEST_ONLY) == -1 && errno == EINVAL);
		CHECK(commit(&bad, 0) == -1 && errno == EINVAL);
		if (i < 2) {
			destroy.blob_id = blob.blob_id;
			CHECK(!ioctl(fd, DRM_IOCTL_MODE_DESTROYPROPBLOB, &destroy));
		}
		read_props(&display, crtc, DRM_MODE_OBJECT_CRTC);
		CHECK(!get(&display, "COLOR_TRANSFORM"));
	}
	printf("KMS_MATRIX:bits=%d invalid=4 rollback=4\n", BITS);
}

static void check_signal(int fence, int ready)
{
	struct pollfd pollfd = { .fd = fence, .events = POLLIN };

	CHECK(fence >= 0 && poll(&pollfd, 1, ready ? 1500 : 0) == ready);
	CHECK(pollfd.revents == (ready ? POLLIN : 0));
	if (ready)
		CHECK(!close(fence));
}

#include "scanout.h"

static void frame_sync(uint32_t bg, uint32_t fg, struct scanout *s, int startup)
{
	struct session session = { .type = 1 };
	struct drm_prime_handle dma = { .handle = buffer.handle, .flags = DRM_CLOEXEC, .fd = -1 };
	struct present unknown = { .crtc = ~0U, .fd = -1 };
	int previous[2] = { -1, -1 };

	_Static_assert(sizeof(session) == 16 && sizeof(unknown) == 12, "session/fence ABI");
	_Static_assert(sizeof(struct submit) == 40 && sizeof(struct transform) == 72, "GEM/blob ABI");
	CHECK(ioctl(fd, 0xc00c6446U, &unknown) == -1 && errno == ENOENT);
	CHECK(!ioctl(fd, 0xc0106443U, &session) && session.id == 0x10000);
	if (s)
		scanout_start(s);
	else
		CHECK(!ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &dma) && dma.fd >= 0);
	for (int i = 0; i < 4; i++) {
		uint32_t index = i + (BITS == 32 ? 1 : 5);
		uint32_t seq = i + (BITS == 32 ? 1 : 6) + (i >= 2);
		struct layer data[2] = {};
		struct hwc_frame hrt = {
			.layers = { data }, .mode = { 1 }, .count = { 2 },
			.head = { -1, -1, -1 }, .tail = { -1, -1, -1 },
		};
		struct request draw = {};
		struct present present = { .crtc = crtc, .fd = -1 };
		struct present sf = { .crtc = crtc, .fd = -2, .index = ~0U };
		struct transform color = { .mode = 1, .feature = seq & 1 };
		struct drm_mode_create_blob blob = { .data = PTR(&color), .length = sizeof(color) };
		struct drm_mode_destroy_blob destroy;
		struct shared_fb *pair = s ? s->pair[i % 2] : NULL;
		int current[2];

		if (s)
			jm_render(s, pair, i);
		for (int j = 0; j < 2; j++) {
			data[j].format = j ? DRM_FORMAT_ABGR8888 : DRM_FORMAT_XBGR8888;
			data[j].ext = -1;
			data[j].width = data[j].sw = WIDTH;
			data[j].height = data[j].sh = HEIGHT;
		}
		CHECK(!ioctl(fd, LAYERS, &hrt) && hrt.index == index && hrt.weight == 800);
		for (int j = 0; j < 16; j += 5)
			color.matrix[j] = 1024;
		CHECK(!ioctl(fd, DRM_IOCTL_MODE_CREATEPROPBLOB, &blob) && blob.blob_id);
		CHECK(!ioctl(fd, 0xc00c6446U, &present) && present.index == seq);
		CHECK(!ioctl(fd, 0xc00c644dU, &sf) && sf.fd == -1 && !sf.index);
		check_signal(present.fd, 0);
		add(&draw, &display, "ACTIVE", 1);
		add(&draw, &display, "LAYERING_IDX", hrt.index);
		add(&draw, &display, "OVERLAP_LAYER_NUM", hrt.hrt_num);
		add(&draw, &display, "PRESENT_FENCE", present.index);
		add(&draw, &display, "COLOR_TRANSFORM", blob.blob_id);
		for (int j = 0; j < 2; j++) {
			struct submit req = { .type = 1, .session = session.id, .layer = j,
				.enable = 1, .fb = pair ? pair[j].fb : (j ? fg : bg), .fd = -1,
				.ion_fd = pair ? pair[j].dma : dma.fd };

			CHECK(!ioctl(fd, 0xc0286442U, &req) && req.index == index);
			current[j] = req.fd;
			check_signal(current[j], 0);
			CHECK(data[j].ovl == j && data[j].ext == -1);
			place(&draw, j, req.fb, &data[j]);
			add(&draw, &layers[j], ENABLE, 1);
			add(&draw, &layers[j], ALPHA, j ? 128 + i : 255);
			add(&draw, &layers[j], "NEXT_BUFF_IDX", req.index);
		}
		if (s && previous[0] >= 0)
			jm_wait(s, previous[0], 5 * i + 4);
		CHECK(!commit(&draw, DRM_MODE_ATOMIC_ALLOW_MODESET | DRM_MODE_ATOMIC_TEST_ONLY));
		check_signal(present.fd, 0);
		for (int j = 0; j < 2; j++)
			if (previous[j] >= 0)
				check_signal(previous[j], 0);
		CHECK(!commit(&draw, DRM_MODE_ATOMIC_ALLOW_MODESET));
		check_signal(present.fd, 1);
		if (s && previous[0] >= 0)
			jm_events(s->gpu, 4, 1);
		read_props(&display, crtc, DRM_MODE_OBJECT_CRTC);
		CHECK(get(&display, "ACTIVE") && get(&display, "COLOR_TRANSFORM") == blob.blob_id);
		EXPECT(0x2c, startup ? 0x103 : 3);
		if (startup) {
			EXPECT(0x102c, 0x100);
			EXPECT(0x24, 0x07000001);
			EXPECT(0x1024, 0x07000005);
		}
		EXPECT(0x50, 0x02803180 + i);
		destroy.blob_id = blob.blob_id;
		CHECK(!ioctl(fd, DRM_IOCTL_MODE_DESTROYPROPBLOB, &destroy));
		/* Only the atomic state owns the blob now. */
		struct transform retained = {};
		struct drm_mode_get_blob live = { .blob_id = blob.blob_id,
			.length = sizeof(retained), .data = PTR(&retained) };
		CHECK(!ioctl(fd, DRM_IOCTL_MODE_GETPROPBLOB, &live) && live.length == sizeof(color));
		CHECK(!memcmp(&retained, &color, sizeof(color)));
		for (int j = 0; j < 2; j++) {
			EXPECT(0x2000 + 4 * j, index);
			EXPECT(0x2074 + 4 * j, 1);
			if (previous[j] >= 0)
				check_signal(previous[j], 1);
			check_signal(current[j], 0);
			previous[j] = current[j];
		}
		if (i == 1 || i == 3) {
			struct request clear = {};
			struct present pending = { .crtc = crtc, .fd = -1 };

			if (i == 1) {
				/* Suspend with a queued fence and no following frame. */
				CHECK(!ioctl(fd, 0xc00c6446U, &pending) && pending.index == seq + 1);
				check_signal(pending.fd, 0);
			}
			add(&clear, &display, "ACTIVE", i == 3);
			add(&clear, &display, "LAYERING_IDX", 0);
			add(&clear, &display, "COLOR_TRANSFORM", 0);
			add(&clear, &display, "PRESENT_FENCE", ~0U);
			for (int j = 0; j < 2; j++) {
				bind_layer(&clear, j, 0);
				add(&clear, &layers[j], "alpha", 65535);
			}
			if (s)
				jm_wait(s, previous[1], 5 * i + 5);
			CHECK(!commit(&clear, DRM_MODE_ATOMIC_ALLOW_MODESET));
			CHECK(ioctl(fd, DRM_IOCTL_MODE_GETPROPBLOB, &live) == -1 && errno == ENOENT);
			if (s)
				jm_events(s->gpu, 4, 1);
			if (i == 1)
				check_signal(pending.fd, 1);
			read_props(&display, crtc, DRM_MODE_OBJECT_CRTC);
			CHECK(get(&display, "ACTIVE") == (i == 3));
			for (int j = 0; j < 2; j++) {
				check_signal(previous[j], 1);
				previous[j] = -1;
			}
		}
	}
	if (s)
		scanout_stop(s);
	else
		CHECK(!close(dma.fd));
	CHECK(!ioctl(fd, 0xc0106444U, &session));
	CHECK(ioctl(fd, 0xc0106444U, &session) == -1 && errno == EFAULT);
	printf("KMS_TIMELINE:bits=%d inputs=8 presents=4 queued=1 sf=0 matrices=4 cycle=1\n", BITS);
}

int main(int argc, char **argv)
{
	struct request start = {}, next = {}, stop = {};
	uint32_t bg, fg, linear;
	int before = argc == 2 && !strcmp(argv[1], "baseline");

	fd = open("/dev/card0", O_RDWR);
	CHECK(fd >= 0);
	discover(before);
	if (!before) {
		check_range(&display, "SKIP_CONFIG", ~0U, 0);
		for (int i = 0; i < ARRAY_SIZE(layers); i++) {
			check_range(&layers[i], ALPHA, 255, 255);
			check_range(&layers[i], ENABLE, 1, 1);
			check_formats(&layers[i]);
		}
		CHECK(property(&layers[0], ALPHA) == property(&layers[1], ALPHA));
		CHECK(property(&layers[0], ENABLE) == property(&layers[1], ENABLE));
	}
	bg = framebuffer(DRM_FORMAT_XBGR8888, 0);
	fg = framebuffer(DRM_FORMAT_ABGR8888, PREMULT);
	linear = framebuffer(DRM_FORMAT_ABGR8888, 0);
	if (argc == 2 && (!strcmp(argv[1], "timeline") || !strcmp(argv[1], "shared") ||
			  !strcmp(argv[1], "routed"))) {
		struct scanout shared = {};

		frame_sync(bg, fg, !strcmp(argv[1], "timeline") ? NULL : &shared, !strcmp(argv[1], "routed"));
		goto free_buffers;
	}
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
		invalid_transforms();
		fade(bg, fg);
		repeat_frame(linear);
		channels(linear);
		route(bg, fg);
		add(&stop, &display, "LAYERING_IDX", 0);
		bind_layer(&stop, 2, 0);
		add(&stop, &layers[2], "alpha", 65535);
	}
	bind_layer(&stop, 1, 0);
	add(&stop, &layers[1], "alpha", 65535);
	add(&stop, &layers[1], "pixel blend mode", 2);
	bind_layer(&stop, 0, 0);
	CHECK(!commit(&stop, 0));
	CHECK(!reg(0x2c));
	if (!before) {
		CHECK(!reg(0x102c) && !(reg(0x324) & 0x77));
		for (int i = 0; i < 3; i++)
			EXPECT(0x2074 + 4 * i, 0);
	}
free_buffers:
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_RMFB, &fg));
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_RMFB, &linear));
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_RMFB, &bg));
	CHECK(!ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &buffer.handle));
	CHECK(!close(fd));
	return 0;
}
