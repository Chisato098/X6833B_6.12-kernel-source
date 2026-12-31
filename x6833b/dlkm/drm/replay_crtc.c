// SPDX-License-Identifier: GPL-2.0-only
/* QEMU only. Kbuild includes the board CRTC before this file. */
#include "mtk_drm_fb.h"
#include "mtk_drm_gem.h"
#include "kms_replay.h"

static struct mtk_drm_plane planes[2];

static void free_buffer(struct drm_gem_object *obj)
{
	drm_gem_object_release(obj);
	kfree(to_mtk_gem_obj(obj));
}

static const struct drm_gem_object_funcs buffer_funcs = {
	.free = free_buffer,
};

/* No mapping or DMA. The fake address is consumed only by the RAM OVL. */
int replay_dumb_create(struct drm_file *file, struct drm_device *dev,
		       struct drm_mode_create_dumb *args)
{
	struct mtk_drm_gem_obj *buf;
	int ret;

	if (args->width != 1080 || args->height != 2460 || args->bpp != 32)
		return -EINVAL;
	buf = kzalloc(sizeof(*buf), GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	args->pitch = ALIGN(args->width, 16) * 4;
	args->size = PAGE_ALIGN(args->height * args->pitch);
	buf->base.funcs = &buffer_funcs;
	drm_gem_private_object_init(dev, &buf->base, args->size);
	buf->dma_addr = 0x10000000;
	buf->size = args->size;
	ret = drm_gem_handle_create(file, &buf->base, &args->handle);
	drm_gem_object_put(&buf->base);
	return ret;
}

static int replay_commit(struct drm_device *dev, struct drm_atomic_state *state, bool nonblock)
{
	int ret;

	if (nonblock || state->async_update)
		return -EOPNOTSUPP;
	ret = drm_atomic_helper_prepare_planes(dev, state);
	if (ret)
		return ret;
	ret = drm_atomic_helper_swap_state(state, true);
	if (ret) {
		drm_atomic_helper_unprepare_planes(dev, state);
		return ret;
	}
	drm_atomic_helper_commit_planes(dev, state, DRM_PLANE_COMMIT_ACTIVE_ONLY);
	drm_atomic_helper_cleanup_planes(dev, state);
	return 0;
}

static const struct drm_mode_config_funcs replay_config = {
	.fb_create = mtk_drm_mode_fb_create,
	.atomic_check = drm_atomic_helper_check_planes,
	.atomic_commit = replay_commit,
};

/* Keep the board state and properties. No interrupts, DSI or clock control. */
static const struct drm_crtc_funcs replay_funcs = {
	.destroy = drm_crtc_cleanup,
	.reset = mtk_drm_crtc_reset,
	.atomic_duplicate_state = mtk_drm_crtc_duplicate_state,
	.atomic_destroy_state = mtk_drm_crtc_destroy_state,
	.atomic_set_property = mtk_drm_crtc_set_property,
	.atomic_get_property = mtk_drm_crtc_get_property,
};

int replay_kms_init(struct drm_device *dev, const struct drm_display_mode *mode)
{
	struct mtk_drm_private *priv = dev->dev_private;
	struct drm_crtc *crtc = priv->crtc[0];
	struct mtk_drm_crtc *screen = to_mtk_crtc(crtc);
	struct drm_mode_modeinfo info = {};
	struct drm_property_blob *blob;
	int ret;

	dev->mode_config.funcs = &replay_config;
	dev->mode_config.max_width = mode->hdisplay;
	dev->mode_config.max_height = mode->vdisplay;
	screen->res_switch = RES_SWITCH_NO_USE;
	screen->planes = planes;
	screen->ddp_mode = DDP_MAJOR;
	priv->usage[0] = DISP_ENABLE;
	for (int i = 0; i < ARRAY_SIZE(planes); i++) {
		ret = mtk_plane_init(dev, &planes[i], i, BIT(0),
				     i ? DRM_PLANE_TYPE_OVERLAY : DRM_PLANE_TYPE_PRIMARY);
		if (ret)
			return ret;
	}
	ret = drm_crtc_init_with_planes(dev, crtc, &planes[0].base, NULL, &replay_funcs, NULL);
	if (ret)
		return ret;
	mtk_drm_crtc_attach_property(crtc);
	drm_mode_config_reset(dev);
	if (!crtc->state || !planes[0].base.state || !planes[1].base.state)
		return -ENOMEM;
	drm_mode_convert_to_umode(&info, mode);
	blob = drm_property_create_blob(dev, sizeof(info), &info);
	if (IS_ERR(blob))
		return PTR_ERR(blob);
	crtc->state->mode_blob = blob;
	crtc->state->adjusted_mode = *mode;
	crtc->state->mode = *mode;
	crtc->state->enable = true;
	crtc->state->active = true;
	return 0;
}
