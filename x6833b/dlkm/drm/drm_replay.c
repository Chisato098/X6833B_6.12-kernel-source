// SPDX-License-Identifier: GPL-2.0-only
/* QEMU only: run the MT6789 layering rules on a software CRTC, without MMIO. */
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <drm/drm_device.h>
#include <drm/drm_drv.h>
#include <drm/drm_file.h>
#include <drm/drm_ioctl.h>
#include <drm/drm_property.h>
#include "mtk_drm_drv.h"
#include "mtk_drm_session.h"
#include "mtk_drm_gem.h"
#include "mtk_dsi.h"
#include "mtk_layering_rule.h"
#include "platform/mtk_drm_6789.h"
#include "x6833b_drm.h"
#include "mtk_disp_pq_helper.h"
#include "mtk_disp_ccorr.h"
#include "pq_replay.h"
#include "kms_replay.h"

static bool picture;
module_param(picture, bool, 0400);
static bool modeset;
module_param(modeset, bool, 0400);
static struct platform_device *pdev;
static struct drm_device *display;
static struct mtk_drm_private board;
static struct mtk_drm_crtc primary;
static struct mtk_crtc_state state;
static struct mtk_drm_helper options[MTK_DRM_OPT_NUM];
/* Compare these bytes to panel-x6833b.ko before running the fixture. */
static struct drm_display_mode hx_modes[] = {
	{ .clock = 379491, .hdisplay = 1080, .hsync_start = 1162, .hsync_end = 1166,
	  .htotal = 1248, .vdisplay = 2460, .vsync_start = 2514, .vsync_end = 2516,
	  .vtotal = 2534 },
	{ .clock = 379529, .hdisplay = 1080, .hsync_start = 1162, .hsync_end = 1166,
	  .htotal = 1248, .vdisplay = 2460, .vsync_start = 3359, .vsync_end = 3361,
	  .vtotal = 3379 },
	{ .clock = 379491, .hdisplay = 1080, .hsync_start = 1162, .hsync_end = 1166,
	  .htotal = 1248, .vdisplay = 2460, .vsync_start = 5048, .vsync_end = 5050,
	  .vtotal = 5068 },
};

static int select_mode(struct drm_panel *panel, struct drm_connector *conn, unsigned int mode)
{
	/* The three X6833B modes use the same MIPI link parameters. */
	return mode < ARRAY_SIZE(hx_modes) ? 0 : -EINVAL;
}

/* Check the real DSI change decision only. Do not issue a CMDQ packet. */
static int check_modes(void)
{
	static struct mtk_crtc_state old;
	static struct mtk_panel_params params = { .data_rate = 1120 };
	static struct mtk_panel_funcs callbacks = { .ext_param_set = select_mode };
	static struct mtk_panel_ext ext = { .params = &params, .funcs = &callbacks };
	static struct mtk_dsi dsi = {
		.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST,
	};
	unsigned int i, j;

	primary.panel_ext = &ext;
	primary.res_switch = RES_SWITCH_NO_USE;
	options[MTK_DRM_OPT_DYN_MIPI_CHANGE].val = 1;
	for (i = 0; i < ARRAY_SIZE(hx_modes); i++) {
		old.prop_val[CRTC_PROP_DISP_MODE_IDX] = i;
		for (j = 0; j < ARRAY_SIZE(hx_modes); j++) {
			state.prop_val[CRTC_PROP_DISP_MODE_IDX] = j;
			if (mtk_dsi_mode_change_index(&dsi, &primary, &old.base) ||
			    primary.mode_change_index != (i == j ? 0 : MODE_DSI_VFP))
				return -EINVAL;
			pr_notice("DSI_MODES:%d->%d flags=%u vfp=%d\n",
				  drm_mode_vrefresh(&hx_modes[i]), drm_mode_vrefresh(&hx_modes[j]),
				  primary.mode_change_index,
				  hx_modes[j].vsync_start - hx_modes[j].vdisplay);
		}
	}
	state.prop_val[CRTC_PROP_DISP_MODE_IDX] = 0;
	primary.panel_ext = NULL;
	return 0;
}

/* The only hardware queries for this fixture are the MT6789 resizer limits.
 * Use the driver's fallback HRT bound (MMQOS off) and no MML or DSI engine.
 */
static int limits(struct mtk_ddp_comp *comp, struct cmdq_pkt *handle,
		  enum mtk_ddp_io_cmd cmd, void *params)
{
	switch (cmd) {
	case OVL_GET_SELFLOOP_SUPPORT:
		return 0;
	case RSZ_GET_TILE_LENGTH:
		*(unsigned int *)params = 1200;
		return 0;
	case RSZ_GET_IN_MAX_HEIGHT:
		*(unsigned int *)params = 4096;
		return 0;
	default:
		return -EINVAL;
	}
}

static const struct mtk_ddp_comp_funcs funcs = { .io_cmd = limits };
static struct mtk_ddp_comp ovl = { .id = DDP_COMPONENT_OVL0_2L, .funcs = &funcs };
static struct mtk_ddp_comp rsz = { .id = DDP_COMPONENT_RSZ0, .funcs = &funcs };

/* Consume both the lookup reference and the reference held for scanout. */
static bool consume_blob(unsigned int id, size_t size)
{
	struct drm_property_blob *blob = drm_property_lookup_blob(display, id);
	bool ok;

	if (!blob)
		return false;
	ok = blob->length == size;
	drm_property_blob_put(blob);
	drm_property_blob_put(blob);
	return ok;
}

static void check_frames(void)
{
	struct mtk_drm_lyeblob_ids *frame, *next;
	unsigned int count = 0;
	bool ok = list_empty(&board.lyeblob_head);

	list_for_each_entry_safe(frame, next, &primary.lyeblob_head, list) {
		unsigned int planes = 0;

		count++;
		ok &= frame->lye_idx == count && frame->ref_cnt == 1 &&
			frame->ref_cnt_mask == 1 && frame->hrt_valid && frame->frame_weight;
		ok &= consume_blob(frame->ddp_blob_id, sizeof(struct mtk_lye_ddp_state));
		for (int i = 0; i < MAX_CRTC; i++) {
			for (int j = 0; j < OVL_LAYER_NR; j++) {
				int id = frame->lye_plane_blob_id[i][j];

				if (!id)
					continue;
				planes++;
				ok &= i == 0;
				ok &= consume_blob(id, sizeof(struct mtk_plane_comp_state));
			}
		}
		ok &= planes > 0;
		list_del(&frame->list);
		kfree(frame);
	}
	ok &= list_empty(&display->mode_config.property_blob_list);
	pr_notice("HRT_BLOBS:frames=%u verified=%d\n", count, ok);
}

static const struct drm_ioctl_desc requests[] = {
	DRM_IOCTL_DEF_DRV(MTK_LAYERING_RULE, mtk_layering_rule_ioctl, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MTK_PQ_FRAME_CONFIG, mtk_drm_ioctl_pq_frame_config, 0),
	DRM_IOCTL_DEF_DRV(MTK_PQ_PROXY_IOCTL, mtk_drm_ioctl_pq_proxy, 0),
	DRM_IOCTL_DEF_DRV(MTK_DUMMY_CMD_ON, replay_control, DRM_MASTER),
};

static const struct file_operations fops = {
	.owner = THIS_MODULE,
	.fop_flags = FOP_UNSIGNED_OFFSET,
	.open = drm_open,
	.release = drm_release,
	.unlocked_ioctl = x6833b_drm_ioctl,
	.compat_ioctl = x6833b_drm_ioctl,
};

static const struct drm_driver driver = {
	.name = "x6833b-hrt",
	.desc = "X6833B MT6789 software layering test",
	.major = 1,
	.fops = &fops,
	.ioctls = requests,
	.num_ioctls = ARRAY_SIZE(requests),
};

static const struct drm_ioctl_desc kms_requests[] = {
	DRM_IOCTL_DEF_DRV(MTK_GEM_SUBMIT, mtk_gem_submit_ioctl, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MTK_SESSION_CREATE, mtk_drm_session_create_ioctl, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MTK_SESSION_DESTROY, mtk_drm_session_destroy_ioctl, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MTK_CRTC_GETFENCE, mtk_drm_crtc_getfence_ioctl, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MTK_CRTC_GETSFFENCE, mtk_drm_crtc_get_sf_fence_ioctl, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MTK_LAYERING_RULE, mtk_layering_rule_ioctl, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MTK_GET_DISPLAY_CAPS, mtk_drm_get_display_caps_ioctl, 0),
	DRM_IOCTL_DEF_DRV(MTK_GET_SESSION_INFO, mtk_drm_get_info_ioctl, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MTK_GET_MASTER_INFO, mtk_drm_get_master_info_ioctl, 0),
	DRM_IOCTL_DEF_DRV(MTK_GET_PQ_CAPS, mtk_drm_ioctl_ccorr_get_pq_caps, 0),
	DRM_IOCTL_DEF_DRV(MTK_DUMMY_CMD_ON, replay_read_ovl, DRM_MASTER),
};

static const struct drm_driver kms = {
	.name = "x6833b-kms",
	.desc = "X6833B MT6789 software KMS test",
	.major = 1,
	.driver_features = DRIVER_MODESET | DRIVER_GEM | DRIVER_ATOMIC,
	.fops = &fops,
	.dumb_create = replay_dumb_create,
	.gem_prime_import = mtk_gem_prime_import,
	.gem_prime_import_sg_table = mtk_gem_prime_import_sg_table,
	.ioctls = kms_requests,
	.num_ioctls = ARRAY_SIZE(kms_requests),
};

/* Read the phone's display options through the BSP parser. The guest node
 * contains only the two property arrays, without a compatible or any MMIO.
 */
static int kms_options(void)
{
	static struct device source;
	struct mtk_drm_helper *parsed = NULL;

	source.of_node = of_find_node_by_path("/x6833b-kms");
	if (!source.of_node)
		return -ENODEV;
	mtk_drm_helper_init(&source, &parsed);
	of_node_put(source.of_node);
	source.of_node = NULL;
	if (!parsed)
		return -ENOMEM;
	memcpy(options, parsed, sizeof(options));
	kfree(parsed);
	if (!options[MTK_DRM_OPT_SPHRT].val || !options[MTK_DRM_OPT_OVL_EXT_LAYER].val ||
	    !options[MTK_DRM_OPT_PRESENT_FENCE].val || !options[MTK_DRM_OPT_USE_CMDQ].val ||
	    !options[MTK_DRM_OPT_COMMIT_NO_WAIT_VBLANK].val || !options[MTK_DRM_OPT_RPO].val ||
	    options[MTK_DRM_OPT_PRIM_DUAL_PIPE].val || options[MTK_DRM_OPT_MML_PRIMARY].val ||
	    options[MTK_DRM_OPT_VIRTUAL_DISP].val || options[MTK_DRM_OPT_VDS_PATH_SWITCH].val ||
	    options[MTK_DRM_OPT_SF_PF].val || options[MTK_DRM_OPT_FRAME_SUBMIT].val ||
	    !options[MTK_DRM_OPT_MMQOS_SUPPORT].val)
		return -EINVAL;
	/* The guest has no interconnect. Use the same fallback as the HRT test. */
	options[MTK_DRM_OPT_MMQOS_SUPPORT].val = 0;
	return 0;
}

static int __init start_replay(void)
{
	const char *model;
	int ret;

	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt") ||
	    !of_device_is_compatible(of_root, "linux,dummy-virt"))
		return -ENODEV;
	if (modeset && picture)
		return -EINVAL;
	pdev = platform_device_register_simple("x6833b-hrt", -1, NULL, 0);
	if (IS_ERR(pdev))
		return PTR_ERR(pdev);
	display = drm_dev_alloc(modeset ? &kms : &driver, &pdev->dev);
	if (IS_ERR(display)) {
		ret = PTR_ERR(display);
		goto fail;
	}
	ret = drmm_mode_config_init(display);
	if (ret)
		goto put;
	/* The layering and KMS tests share the same platform and timings. */
	display->dev_private = &board;
	board.data = &mt6789_mmsys_driver_data;
	board.drm = display;
	board.crtc[0] = &primary.base;
	board.ddp_comp[ovl.id] = &ovl;
	board.ddp_comp[rsz.id] = &rsz;
	board.helper_opt = options;
	options[MTK_DRM_OPT_SPHRT].val = 1;
	options[MTK_DRM_OPT_OVL_EXT_LAYER].val = 1;
	options[MTK_DRM_OPT_CLEAR_LAYER].val = 1;
	options[MTK_DRM_OPT_RPO].val = 1;
	mutex_init(&board.lyeblob_list_mutex);
	mutex_init(&board.commit.lock);
	INIT_LIST_HEAD(&board.lyeblob_head);
	primary.path_data = board.data->main_path_data;
	primary.avail_modes_num = ARRAY_SIZE(hx_modes);
	primary.avail_modes = hx_modes;
	mutex_init(&primary.mml_cfg_dc_lock);
	INIT_LIST_HEAD(&primary.lyeblob_head);
	if (modeset || picture) {
		ret = kms_options();
		if (ret)
			goto put;
	}
	if (modeset) {
		ret = replay_kms_init(display, &hx_modes[0]);
		if (ret)
			goto put;
		mtk_layering_rule_init(display);
		ret = drm_dev_register(display, 0);
		if (ret) {
			replay_kms_stop(display);
			goto put;
		}
		return 0;
	}
	primary.base.dev = display;
	primary.base.state = &state.base;
	state.base.crtc = &primary.base;
	state.base.adjusted_mode = hx_modes[0];
	state.base.mode = hx_modes[0];
	ret = check_modes();
	if (ret)
		goto put;
	list_add(&primary.base.head, &display->mode_config.crtc_list);
	mtk_layering_rule_init(display);
	if (picture) {
		ret = replay_pq_start(display);
		if (ret)
			goto remove_crtc;
	}
	ret = drm_dev_register(display, 0);
	if (!ret)
		return 0;
	if (picture)
		replay_pq_stop();
remove_crtc:
	list_del(&primary.base.head);
put:
	drm_dev_put(display);
fail:
	platform_device_unregister(pdev);
	return ret;
}

static void __exit stop_replay(void)
{
	drm_dev_unregister(display);
	if (modeset) {
		replay_kms_stop(display);
		pr_notice("KMS_STOP:buffers=%d\n", display->mode_config.num_fb);
	} else if (picture)
		replay_pq_stop();
	else
		check_frames();
	if (!modeset)
		list_del(&primary.base.head);
	drm_dev_put(display);
	platform_device_unregister(pdev);
}

module_init(start_replay);
module_exit(stop_replay);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU virt only: MT6789 HRT replay");
