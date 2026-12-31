// SPDX-License-Identifier: GPL-2.0-only
/* QEMU only. Replay the V753 primary display sequence through Android libdrm. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>

#define COUNT(a) (sizeof(a) / sizeof(*(a)))
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "LIBDRM_FAIL:%d errno=%d %s\n", \
					  __LINE__, errno, #x); exit(1); } } while (0)
#define WIDTH 1080
#define HEIGHT 2460
#define PREMULT 0x0a00000000000001ULL

/* DrmModeCrtc and DrmModePlane enumerate by name. The last CRTC property
 * is queried during discovery, but submitted only on virtual display 2.
 */
static const char *const crtc_names[] = {
	"ACTIVE", "MODE_ID", "OVERLAP_LAYER_NUM", "LAYERING_IDX", "PRESENT_FENCE",
	"SF_PRESENT_FENCE", "DOZE_ACTIVE", "OUTPUT_ENABLE", "OUTPUT_BUFF_IDX",
	"OUTPUT_X", "OUTPUT_Y", "OUTPUT_WIDTH", "OUTPUT_HEIGHT", "INTF_BUFF_IDX",
	"OUTPUT_FB_ID", "DISP_MODE_IDX", "COLOR_TRANSFORM", "USER_SCEN", "HBM_ENABLE",
	"HDR_ENABLE", "MSYNC2_0_ENABLE", "OVL_DSI_SEQ", "SKIP_CONFIG",
};
static const char *const plane_names[] = {
	"CRTC_ID", "FB_ID", "CRTC_X", "CRTC_Y", "CRTC_W", "CRTC_H",
	"SRC_X", "SRC_Y", "SRC_W", "SRC_H", "NEXT_BUFF_IDX", "DATASPACE", "VPITCH",
	"COMPRESS", "PLANE_PROP_PLANE_ALPHA", "PLANE_PROP_ALPHA_CON", "DIM_COLOR",
	"IS_MML", "MML_SUBMIT",
};
static const char *const conn_names[] = { "DPMS", "CRTC_ID" };
struct object {
	uint32_t id, prop[COUNT(crtc_names)];
	uint64_t value[COUNT(crtc_names)];
};
static struct object screen, planes[15], conn;
static int fd, baseline;

static unsigned int query(struct object *obj, uint32_t id, uint32_t type,
			  const char *const *names, unsigned int count)
{
	drmModeObjectProperties *list = drmModeObjectGetProperties(fd, id, type);
	unsigned int found = 0;

	CHECK(list && list->count_props && count <= COUNT(obj->prop));
	*obj = (struct object){ .id = id };
	for (uint32_t i = 0; i < list->count_props; i++) {
		drmModePropertyRes *p = drmModeGetProperty(fd, list->props[i]);

		CHECK(p && p->prop_id && p->prop_id == list->props[i]);
		for (unsigned int j = 0; j < count; j++) {
			if (strcmp(p->name, names[j]))
				continue;
			CHECK(!obj->prop[j]);
			if (type == DRM_MODE_OBJECT_CRTC && !strcmp(p->name, "SKIP_CONFIG")) {
				CHECK(p->flags == (DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_RANGE));
				CHECK(p->count_values == 2 && !p->values[0] && p->values[1] == UINT32_MAX);
			}
			obj->prop[j] = p->prop_id;
			obj->value[j] = list->prop_values[i];
			found++;
		}
		drmModeFreeProperty(p);
	}
	drmModeFreeObjectProperties(list);
	return found;
}

static void crtc_props(void)
{
	CHECK(query(&screen, screen.id, DRM_MODE_OBJECT_CRTC, crtc_names, COUNT(crtc_names)) ==
	      COUNT(crtc_names) - baseline);
	CHECK((screen.prop[22] == 0) == baseline && screen.value[1]);
}

static void discover(drmModeModeInfo *mode)
{
	uint32_t master = 0, caps[13] = {0}, seen = 0;
	drmModeRes *res;
	drmModeCrtc *crtc;
	drmModeConnector *lcd;
	drmModeEncoder *enc;
	drmModePlaneRes *list;
	int other;

	CHECK(!ioctl(fd, 0xc004644cU, &master) && master == 1);
	other = open("/dev/dri/card0", O_RDWR);
	CHECK(other >= 0 && !ioctl(other, 0xc004644cU, &master) && !master);
	CHECK(!close(other));
	CHECK(!ioctl(fd, 0xc0346448U, caps) && caps[0] == 0x6789 && caps[1] == 0x9047);
	CHECK(!caps[2] && caps[3] == 1200 && caps[4] == 4096 && !caps[5] && !caps[12]);
	CHECK(!drmSetClientCap(fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1));
	CHECK(!drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1));
	CHECK(!drmSetClientCap(fd, DRM_CLIENT_CAP_WRITEBACK_CONNECTORS, 1));
	res = drmModeGetResources(fd);
	CHECK(res && res->count_crtcs == 1 && res->count_encoders == 1 && res->count_connectors == 1);
	CHECK(res->min_width == 1 && res->min_height == 1 && res->max_width == 8192 && res->max_height == 8192);
	crtc = drmModeGetCrtc(fd, res->crtcs[0]);
	CHECK(crtc && crtc->mode_valid && crtc->width == WIDTH && crtc->height == HEIGHT);
	screen.id = crtc->crtc_id;
	crtc_props();
	CHECK(screen.value[0] && !screen.value[22]);
	drmModeFreeCrtc(crtc);
	enc = drmModeGetEncoder(fd, res->encoders[0]);
	CHECK(enc && enc->possible_crtcs == 1 && enc->crtc_id == screen.id);
	lcd = drmModeGetConnector(fd, res->connectors[0]);
	CHECK(lcd && lcd->connection == DRM_MODE_CONNECTED && lcd->connector_type == DRM_MODE_CONNECTOR_DSI);
	CHECK(lcd->count_modes == 3 && lcd->count_encoders == 1 && lcd->encoder_id == enc->encoder_id);
	CHECK(lcd->mmWidth == 64 && lcd->mmHeight == 129);
	CHECK(query(&conn, lcd->connector_id, DRM_MODE_OBJECT_CONNECTOR, conn_names, COUNT(conn_names)) == 2);
	CHECK(conn.value[1] == screen.id);
	for (int i = 0; i < lcd->count_modes; i++) {
		drmModeModeInfo *m = &lcd->modes[i];

		CHECK(m->hdisplay == WIDTH && m->vdisplay == HEIGHT && m->htotal == 1248);
		if (m->type & DRM_MODE_TYPE_PREFERRED) {
			CHECK(!i && m->vrefresh == 120);
			*mode = *m;
		}
		seen |= m->vrefresh == 120 ? 1 : m->vrefresh == 90 ? 2 : m->vrefresh == 60 ? 4 : 0;
	}
	CHECK(seen == 7 && mode->vtotal == 2534);
	drmModeFreeConnector(lcd);
	drmModeFreeEncoder(enc);
	list = drmModeGetPlaneResources(fd);
	CHECK(list && list->count_planes == COUNT(planes));
	for (unsigned int i = 0; i < COUNT(planes); i++) {
		drmModePlane *p = drmModeGetPlane(fd, list->planes[i]);

		CHECK(p && p->possible_crtcs == 1 && p->count_formats == 24);
		CHECK(query(&planes[i], p->plane_id, DRM_MODE_OBJECT_PLANE, plane_names,
			    COUNT(plane_names)) == COUNT(plane_names));
		drmModeFreePlane(p);
	}
	drmModeFreePlaneResources(list);
	drmModeFreeResources(res);
	printf("LIBDRM_DISCOVERY:master=1 peer=0 caps=2,3,5 modes=120,90,60 crtc=%s planes=15x19\n",
	       baseline ? "22/23 missing=SKIP_CONFIG" : "23/23 SKIP_CONFIG=0");
}

static uint32_t add_fb(uint32_t w, uint32_t h, uint32_t format, uint32_t handle,
		       uint32_t pitch, uint64_t modifier)
{
	uint32_t fb = 0, handles[4] = {handle}, pitches[4] = {pitch}, offsets[4] = {0};
	uint64_t mods[4] = {modifier};

	CHECK(!drmModeAddFB2WithModifiers(fd, w, h, format, handles, pitches, offsets, mods,
					 &fb, DRM_MODE_FB_MODIFIERS) && fb);
	return fb;
}

static uint32_t reg(uint32_t offset)
{
	CHECK(!ioctl(fd, 0xc0046457U, &offset));
	return offset;
}

static void add(drmModeAtomicReq *req, const struct object *o, uint32_t idx, uint64_t val)
{
	CHECK(idx < COUNT(o->prop) && o->prop[idx]);
	CHECK(drmModeAtomicAddProperty(req, o->id, o->prop[idx], val) >= 0);
}

static void draw(uint32_t base, uint32_t top, int dim, unsigned int alpha)
{
	drmModeAtomicReq *req = drmModeAtomicAlloc();

	CHECK(req);
	for (int i = 0; i < 2; i++) {
		const struct object *p = &planes[i];
		uint64_t values[] = { screen.id, i ? top : base, 0, 0, WIDTH, HEIGHT,
			0, 0, WIDTH << 16, HEIGHT << 16, UINT32_MAX, 0x8810000,
			i && dim ? 4096 : HEIGHT, 0, i ? alpha : 255, 1 };

		add(req, p, 1, values[1]);
		if (i && dim)
			add(req, p, 16, 0xff102030);
		for (unsigned int j = 0; j < COUNT(values); j++)
			if (j != 1)
				add(req, p, j, values[j]);
		add(req, p, 17, 0);
	}
	add(req, &screen, 21, 42);
	CHECK(!drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, NULL));
	drmModeAtomicFree(req);
	CHECK(reg(0x2c) == 3 && reg(0x30) == 0x010020ff);
	CHECK(reg(0x50) == ((dim ? 0x10001100U : 0x02803100U) | alpha));
	if (dim)
		CHECK(reg(0x260) == 0xff102030);
	crtc_props();
	CHECK(screen.value[0] && screen.value[21] == 42 && !screen.value[22]);
}

static void repeat(void)
{
	drmModeAtomicReq *req = drmModeAtomicAlloc();

	CHECK(req);
	add(req, &screen, 22, 1);
	add(req, &planes[1], 14, 17);
	CHECK(!drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_TEST_ONLY, NULL));
	crtc_props();
	CHECK(!screen.value[22] && reg(0x50) == 0x100011ff);
	CHECK(!drmModeAtomicCommit(fd, req, 0, NULL));
	drmModeAtomicFree(req);
	crtc_props();
	CHECK(screen.value[22] == 1 && reg(0x50) == 0x100011ff);
}

static void power(int active)
{
	drmModeAtomicReq *req = drmModeAtomicAlloc();

	CHECK(req);
	add(req, &screen, 0, active);
	add(req, &screen, 6, 0);
	CHECK(!drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, NULL));
	drmModeAtomicFree(req);
	crtc_props();
	CHECK(screen.value[0] == (unsigned int)active && !screen.value[6]);
}

int main(int argc, char **argv)
{
	struct drm_mode_create_dumb dumb = { .width = WIDTH, .height = HEIGHT, .bpp = 8 };
	struct drm_mode_create_dumb rgba = { .width = WIDTH, .height = HEIGHT, .bpp = 32 };
	uint32_t session[4] = {1}, info[5] = {0x10000, 0, 0, 0, 0xabcd1234};
	drmModeModeInfo mode = {0};
	drmModeAtomicReq *stop;
	drmModeRes *res;
	uint32_t dim, first, base, fg;

	baseline = argc == 2 && !strcmp(argv[1], "baseline");
	CHECK(argc == 1 || baseline);
	fd = open("/dev/dri/card0", O_RDWR);
	CHECK(fd >= 0);
	discover(&mode);
	dim = add_fb(4096, 4096, DRM_FORMAT_C8, 0xff44696d, 4096, PREMULT);
	CHECK(!drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &dumb));
	CHECK(dumb.pitch == WIDTH && dumb.size == WIDTH * HEIGHT && dumb.handle);
	first = add_fb(WIDTH, HEIGHT, DRM_FORMAT_RGB332, dumb.handle, dumb.pitch, 0);
	CHECK(!drmModeSetCrtc(fd, screen.id, first, 0, 0, &conn.id, 1, &mode));
	CHECK(!reg(0x2c));
	CHECK(!ioctl(fd, 0xc0106443U, session) && session[3] == info[0]);
	CHECK(!ioctl(fd, 0xc010644aU, info));
	/* No LK tag and no real IRQs: the board's fallback is 60 Hz x 100. */
	CHECK(info[0] == session[3] && info[1] == 6000 && info[2] == 69170 && info[3] == 157560);
	CHECK(info[4] == 0xabcd1234);
	puts("LIBDRM_MODESET:rgb332=8 pitch=1080 dim=4096x4096 session=16 um=69170x157560");
	CHECK(!drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &rgba));
	base = add_fb(WIDTH, HEIGHT, DRM_FORMAT_XBGR8888, rgba.handle, rgba.pitch, 0);
	fg = add_fb(WIDTH, HEIGHT, DRM_FORMAT_ABGR8888, rgba.handle, rgba.pitch, PREMULT);
	draw(base, dim, 1, 255);
	if (!baseline)
		repeat();
	draw(base, dim, 1, 33);
	draw(base, fg, 0, 199);
	power(0);
	power(1);
	draw(base, dim, 1, 0);
	draw(base, fg, 0, 255);
	stop = drmModeAtomicAlloc();
	CHECK(stop);
	for (unsigned int i = 0; i < COUNT(planes); i++) {
		add(stop, &planes[i], 0, 0);
		add(stop, &planes[i], 1, 0);
	}
	CHECK(!drmModeAtomicCommit(fd, stop, DRM_MODE_ATOMIC_ALLOW_MODESET, NULL));
	drmModeAtomicFree(stop);
	CHECK(!reg(0x2c) && !drmModeRmFB(fd, first) && !drmModeRmFB(fd, dim));
	CHECK(!drmModeRmFB(fd, base) && !drmModeRmFB(fd, fg));
	CHECK(!drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dumb.handle));
	CHECK(!drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &rgba.handle));
	res = drmModeGetResources(fd);
	CHECK(res && !res->count_fbs);
	drmModeFreeResources(res);
	CHECK(!ioctl(fd, 0xc0106444U, session) && !close(fd));
	puts("LIBDRM_PRIMARY:dim=3 rgba=2 retained=1 blank=1 resume=1 buffers=0");
	return 0;
}
