// SPDX-License-Identifier: GPL-2.0-only
/* QEMU only. Kbuild includes the board CRTC before this file. */
#include <drm/drm_probe_helper.h>
#include <drm/drm_simple_kms_helper.h>
#include <linux/dma-buf.h>
#include <linux/dma-resv.h>
#include "mtk_drm_fb.h"
#include "mtk_drm_gem.h"
#include "mtk_drm_graphics_base.h"
#include "kms_replay.h"

static struct mtk_drm_plane planes[OVL_LAYER_NR];
static struct mtk_dsi output;
static unsigned int frames, released, errors;
static unsigned int presented, matrices, blanks, resumes;
static unsigned int imported, shared;

static void free_buffer(struct drm_gem_object *obj)
{
	drm_gem_object_release(obj);
	kfree(to_mtk_gem_obj(obj));
}

static const struct drm_gem_object_funcs buffer_funcs = {
	.free = free_buffer,
};

/* The RGB332 modeset buffer follows the BSP allocation path. The 32bpp
 * register tests use a fixed address, consumed only by the RAM OVL.
 */
int replay_dumb_create(struct drm_file *file, struct drm_device *dev,
		       struct drm_mode_create_dumb *args)
{
	struct mtk_drm_gem_obj *buf;
	int ret;

	if (args->width != 1080 || args->height != 2460)
		return -EINVAL;
	if (args->bpp == 8)
		return mtk_drm_gem_dumb_create(file, dev, args);
	if (args->bpp != 32)
		return -EINVAL;
	buf = kzalloc(sizeof(*buf), GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	args->pitch = ALIGN(args->width, 16) * 4;
	/* Also reserve the MT6789 32x8 AFBC tiles and their 16-byte headers. */
	args->size = PAGE_ALIGN(ALIGN(args->height, 8) * args->pitch +
		ALIGN((args->pitch / 128) * DIV_ROUND_UP(args->height, 8) * 16, 1024));
	buf->base.funcs = &buffer_funcs;
	drm_gem_private_object_init(dev, &buf->base, args->size);
	buf->dma_addr = 0x10000000;
	buf->size = args->size;
	ret = drm_gem_handle_create(file, &buf->base, &args->handle);
	drm_gem_object_put(&buf->base);
	return ret;
}

static void release_frame(struct drm_crtc *crtc, struct mtk_drm_lyeblob_ids *ids)
{
	if (ids->ref_cnt != 1 || ids->ref_cnt_mask != BIT(0) || ids->free_cnt_mask != BIT(0))
		errors++;
	mtk_crtc_free_lyeblob_ids(crtc, ids);
	mtk_crtc_free_ddpblob_ids(crtc, ids);
	released++;
}

/* The actual atomic check/commit, plane dispatch and GCE slot writes run.
 * Replace hardware CRTC setup and IRQ completion with synchronous RAM I/O.
 */
static void replay_begin(struct drm_crtc *crtc, struct drm_atomic_state *atomic)
{
	struct mtk_crtc_state *old = to_mtk_crtc_state(drm_atomic_get_old_crtc_state(atomic, crtc));
	struct mtk_crtc_state *state = to_mtk_crtc_state(crtc->state);
	struct mtk_drm_private *priv = crtc->dev->dev_private;
	struct mtk_drm_crtc *screen = to_mtk_crtc(crtc);
	struct mtk_drm_lyeblob_ids *ids, *next;
	unsigned int index = state->prop_val[CRTC_PROP_LYE_IDX];
	bool found = false;

	state->cmdq_handle = &replay_ovl_packet;
	if (!index)
		return;
	mutex_lock(&priv->lyeblob_list_mutex);
	list_for_each_entry_safe(ids, next, &screen->lyeblob_head, list) {
		struct drm_property_blob *blob;

		if (ids->lye_idx < index) {
			release_frame(crtc, ids);
			continue;
		}
		if (ids->lye_idx != index)
			break;
		found = true;
		frames++;
		blob = drm_property_lookup_blob(crtc->dev, ids->ddp_blob_id);
		if (!blob || blob->length != sizeof(state->lye_state) ||
		    memcmp(blob->data, &state->lye_state, sizeof(state->lye_state)) ||
		    !ids->hrt_valid || !ids->frame_weight || !list_empty(&priv->lyeblob_head))
			errors++;
		drm_property_blob_put(blob);
		mtk_crtc_get_plane_comp_state(crtc, old, state, state->cmdq_handle);
		for (int i = 0; i < screen->layer_nr; i++) {
			struct mtk_plane_state *ps = to_mtk_plane_state(planes[i].base.state);

			if (ps->base.crtc && !ps->comp_state.comp_id)
				errors++;
		}
		break;
	}
	if (!found)
		errors++;
	mutex_unlock(&priv->lyeblob_list_mutex);
}

/* Match the live HWC submission to the framebuffer. The independent KMS
 * guest uses its own dumb objects and never reaches this check. The other
 * guest must have exactly one Mali and one display attachment per buffer.
 */
static bool replay_shared(struct drm_plane_state *state, unsigned int session, unsigned int layer,
			  struct drm_gem_object *obj)
{
	struct dma_buf *dma = obj->import_attach->dmabuf;
	struct dma_buf_attachment *a;
	struct mtk_fence_info *info = mtk_fence_get_layer_info(session, layer);
	struct mtk_fence_buf_info *buf;
	unsigned int idx = to_mtk_plane_state(state)->pending.prop_val[PLANE_PROP_NEXT_BUFF_IDX];
	unsigned int count = 0, gpu = 0, ovl = 0, fences = 0;

	if (!info || !info->inited || !idx || !dma || obj->resv != dma->resv ||
	    obj->size != dma->size || !dma_resv_trylock(dma->resv))
		return false;
	list_for_each_entry(a, &dma->attachments, node) {
		count++;
		if (a == obj->import_attach && a->dev == obj->dev->dev)
			ovl++;
		else if (!strcmp(dev_name(a->dev), "70180000.mali") && a->dev->driver &&
			 !strcmp(a->dev->driver->name, "mali"))
			gpu++;
	}
	dma_resv_unlock(dma->resv);
	mutex_lock(&info->sync_lock);
	list_for_each_entry(buf, &info->buf_list, list)
		if (buf->idx == idx && buf->layer_id == layer && buf->buf_hnd == dma)
			fences++;
	mutex_unlock(&info->sync_lock);
	return count == 2 && gpu == 1 && ovl == 1 && fences == 1;
}

/* The IRQ and physical encoder are absent on virt. Consume the actual
 * pending indices and subtractors from the RAM packet after plane updates.
 * The primary session exists only in the timeline client.
 */
static bool replay_address(struct drm_crtc *crtc, struct drm_plane_state *state, u32 i)
{
	struct drm_framebuffer *fb = state->fb;
	struct mtk_plane_pending_state *p = &to_mtk_plane_state(state)->pending;
	u32 body = 0xf40 + 0x20 * i, header = body + 4;
	dma_addr_t start = mtk_fb_get_dma(fb);

	if (!start || replay_read_ovl(crtc->dev, &body, NULL) || !body)
		return false;
	if (!p->prop_val[PLANE_PROP_COMPRESS])
		return body == start;
	/* The gralloc client imports an uncropped 1080x2460 AFBC surface.
	 * Check both programmed addresses against the same PRIME allocation:
	 * 34 x 308 superblocks, each with 16 bytes of header and 1 KiB body.
	 */
	return !p->src_x && !p->src_y && p->width == 1080 && p->height == 2460 &&
		p->pitch == 4352 && (p->prop_val[PLANE_PROP_VPITCH] == 2460 ||
				     p->prop_val[PLANE_PROP_VPITCH] == 2464) &&
		mtk_fb_get_size(fb) == 10891264 && !replay_read_ovl(crtc->dev, &header, NULL) &&
		header == start && body == start + 164 * SZ_1K;
}

static void replay_flush(struct drm_crtc *crtc, struct drm_atomic_state *atomic)
{
	struct mtk_crtc_state *state = to_mtk_crtc_state(crtc->state);
	unsigned int present = state->prop_val[CRTC_PROP_PRES_FENCE_IDX];
	int session = mtk_get_session_id(crtc);

	if (session != MAKE_MTK_SESSION(MTK_SESSION_PRIMARY, 0))
		return;
	/* PRIME imports exercise the board scatter/gather and framebuffer
	 * callbacks. Check what the RAM OVL latched; never perform DMA here.
	 */
	for (int i = 0; i < 2; i++) {
		struct drm_framebuffer *fb = planes[i].base.state->fb;
		struct drm_gem_object *obj;

		if (!fb)
			continue;
		obj = mtk_fb_get_gem_obj(fb);
		if (!obj || !obj->import_attach)
			continue;
		if (!replay_address(crtc, planes[i].base.state, i) || mtk_drm_fb_is_secure(fb) ||
		    obj->size != mtk_fb_get_size(fb) || !to_mtk_gem_obj(obj)->sg)
			errors++;
		if (replay_shared(planes[i].base.state, session, i, obj))
			shared++;
		else
			errors++;
		imported++;
	}
	if (state->prop_val[CRTC_PROP_COLOR_TRANSFORM]) {
		struct disp_ccorr_config *cfg = mtk_crtc_get_color_matrix_data(crtc);

		static_assert(sizeof(*cfg) == 72);
		if (!cfg || cfg->mode != 1 || cfg->featureFlag != (present & 1))
			errors++;
		else {
			for (int i = 0; i < 16; i++)
				if (cfg->color_matrix[i] != (i % 5 ? 0 : 1024))
					errors++;
			matrices++;
		}
	}
	mtk_crtc_release_input_layer_fence(crtc, session);
	if (present && present != ~0U && mtk_release_present_fence(session, present, ktime_get()) == 1)
		presented++;
}

static void replay_disable(struct drm_crtc *crtc, struct drm_atomic_state *atomic)
{
	struct mtk_drm_private *priv = crtc->dev->dev_private;
	int session = mtk_get_session_id(crtc);

	if (session == MAKE_MTK_SESSION(MTK_SESSION_PRIMARY, 0)) {
		/* The same release path used by mtk_drm_crtc_suspend(). */
		mtk_drm_crtc_release_fence(crtc);
		priv->power_state = false;
		to_mtk_crtc(crtc)->enabled = false;
		blanks++;
	}
}

static void replay_enable(struct drm_crtc *crtc, struct drm_atomic_state *atomic)
{
	struct mtk_drm_private *priv = crtc->dev->dev_private;

	if (mtk_get_session_id(crtc) == MAKE_MTK_SESSION(MTK_SESSION_PRIMARY, 0)) {
		priv->power_state = true;
		to_mtk_crtc(crtc)->enabled = true;
		resumes++;
	}
}

/* In the combined GPU guest this module provides symbols for GED, thermal
 * and CCCI until poweroff. Report live counts without detaching providers.
 */
static int replay_counts(char *buf, const struct kernel_param *param)
{
	return sysfs_emit(buf, "%u %u %u %u %u %u %u %u\n", frames, presented,
			  matrices, blanks, resumes, imported, shared, errors);
}

static const struct kernel_param_ops counts_ops = { .get = replay_counts };
module_param_cb(kms_counts, &counts_ops, NULL, 0400);

static const struct drm_crtc_helper_funcs replay_helpers = {
	.atomic_begin = replay_begin,
	.atomic_flush = replay_flush,
	.atomic_disable = replay_disable,
	.atomic_enable = replay_enable,
};

/* Keep the board state and properties. No interrupts, DSI or clock control. */
static const struct drm_crtc_funcs replay_funcs = {
	.set_config = drm_atomic_helper_set_config,
	.destroy = drm_crtc_cleanup,
	.reset = mtk_drm_crtc_reset,
	.atomic_duplicate_state = mtk_drm_crtc_duplicate_state,
	.atomic_destroy_state = mtk_drm_crtc_destroy_state,
	.atomic_set_property = mtk_drm_crtc_set_property,
	.atomic_get_property = mtk_drm_crtc_get_property,
};

static const struct drm_connector_funcs connector_funcs = {
	.destroy = drm_connector_cleanup,
	.fill_modes = drm_helper_probe_single_connector_modes,
	.reset = drm_atomic_helper_connector_reset,
	.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

static int get_modes(struct drm_connector *connector)
{
	struct mtk_drm_crtc *screen = output.ddp_comp.mtk_crtc;
	int i;

	/* These come from the V908 panel descriptor, independently of the
	 * micrometre values returned by MTK_GET_SESSION_INFO.
	 */
	connector->display_info.width_mm = 64;
	connector->display_info.height_mm = 129;
	for (i = 0; i < screen->avail_modes_num; i++) {
		struct drm_display_mode *mode;

		mode = drm_mode_duplicate(connector->dev, &screen->avail_modes[i]);
		if (!mode)
			break;
		mode->type = DRM_MODE_TYPE_DRIVER | (i ? 0 : DRM_MODE_TYPE_PREFERRED);
		drm_mode_set_name(mode);
		drm_mode_probed_add(connector, mode);
	}
	return i;
}

static const struct drm_connector_helper_funcs connector_helpers = { .get_modes = get_modes };

static int panel_info(struct mtk_ddp_comp *comp, struct cmdq_pkt *pkt,
		      enum mtk_ddp_io_cmd cmd, void *data)
{
	switch (cmd) {
	case REQ_PANEL_EXT:
		*(struct mtk_panel_ext **)data = output.ext;
		return 0;
	case DSI_GET_MODE_BY_MAX_VREFRESH:
		*(struct drm_display_mode **)data = comp->mtk_crtc->avail_modes;
		return 0;
	default:
		return -EINVAL;
	}
}

static const struct mtk_ddp_comp_funcs dsi_funcs = { .io_cmd = panel_info };

int replay_kms_init(struct drm_device *dev, const struct drm_display_mode *mode)
{
	static struct mtk_panel_params params = {
		.data_rate = 1120, .lcm_color_mode = MTK_DRM_COLOR_MODE_DISPLAY_P3,
		.physical_width_um = 69170, .physical_height_um = 157560,
	};
	static struct mtk_panel_ext ext = { .params = &params };
	struct mtk_drm_private *priv = dev->dev_private;
	struct drm_crtc *crtc = priv->crtc[0];
	struct mtk_drm_crtc *screen = to_mtk_crtc(crtc);
	struct drm_mode_modeinfo info = {};
	struct drm_property_blob *blob;
	int ret;

	replay_bind_driver(dev);
	dev_set_drvdata(dev->dev, priv);
	mtk_fence_init();
	priv->power_state = true;
	/* mtk_drm_bind() bounds framebuffers, independently of the LCD mode.
	 * In particular DrmModeResource::initDimFbId uses a 4096x4096 C8 FB.
	 */
	dev->mode_config.min_width = dev->mode_config.min_height = 1;
	dev->mode_config.max_width = dev->mode_config.max_height = 8192;
	screen->res_switch = RES_SWITCH_NO_USE;
	screen->planes = planes;
	screen->layer_nr = ARRAY_SIZE(planes);
	screen->ddp_mode = DDP_MAJOR;
	screen->enabled = true;
	mutex_init(&screen->lock);
	mutex_init(&screen->mml_lock);
	output.ddp_comp.id = DDP_COMPONENT_DSI0;
	output.ddp_comp.funcs = &dsi_funcs;
	output.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST;
	output.ext = &ext;
	screen->panel_ext = &ext;
	priv->rsz_in_max[0] = 1200;
	priv->rsz_in_max[1] = 4096;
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
	replay_bind_ovl(crtc, &output.ddp_comp);
	drm_crtc_helper_add(crtc, &replay_helpers);
	mtk_drm_crtc_attach_property(crtc);
	ret = x6833b_attach_skip_config(crtc);
	if (ret)
		return ret;
	ret = drm_simple_encoder_init(dev, &output.encoder, DRM_MODE_ENCODER_DSI);
	if (ret)
		return ret;
	output.encoder.possible_crtcs = drm_crtc_mask(crtc);
	ret = drm_connector_init(dev, &output.conn, &connector_funcs, DRM_MODE_CONNECTOR_DSI);
	if (ret)
		return ret;
	drm_connector_helper_add(&output.conn, &connector_helpers);
	ret = drm_connector_attach_encoder(&output.conn, &output.encoder);
	if (ret)
		return ret;
	drm_mode_config_reset(dev);
	if (!crtc->state || !output.conn.state)
		return -ENOMEM;
	for (int i = 0; i < ARRAY_SIZE(planes); i++)
		if (!planes[i].base.state)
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
	crtc->state->connector_mask = drm_connector_mask(&output.conn);
	crtc->state->encoder_mask = drm_encoder_mask(&output.encoder);
	output.conn.state->best_encoder = &output.encoder;
	output.conn.state->crtc = crtc;
	drm_connector_get(&output.conn);
	return replay_start_ovl(crtc);
}

void replay_kms_stop(struct drm_device *dev)
{
	struct mtk_drm_private *priv = dev->dev_private;
	struct drm_crtc *crtc = priv->crtc[0];
	struct mtk_drm_crtc *screen = to_mtk_crtc(crtc);
	struct mtk_drm_lyeblob_ids *ids, *next;

	list_for_each_entry_safe(ids, next, &screen->lyeblob_head, list)
		release_frame(crtc, ids);
	if (!list_empty(&priv->lyeblob_head) || !list_empty(&screen->lyeblob_head))
		errors++;
	output.conn.state->crtc = NULL;
	drm_connector_put(&output.conn);
	replay_fence_stop();
	dev_set_drvdata(dev->dev, NULL);
	pr_notice("KMS_SYNC:presented=%u matrices=%u blanks=%u resumes=%u\n",
		  presented, matrices, blanks, resumes);
	pr_notice("KMS_HRT:applied=%u released=%u errors=%u\n", frames, released, errors);
}
