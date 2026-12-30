// SPDX-License-Identifier: GPL-2.0-only
/* QEMU-only panel and layering callbacks for the real DRM core and converter. */
#include <linux/compat.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <drm/drm_device.h>
#include <drm/drm_drv.h>
#include <drm/drm_file.h>
#include <drm/drm_ioctl.h>
#include <uapi/drm/mediatek_drm.h>
#include "mtk-mml.h"
#include "x6833b_drm.h"

static struct platform_device *pdev;
static struct drm_device *testdev;

static int boot_frame(struct drm_mtk_layering_info *info)
{
	struct drm_mtk_layer_config *l = info->input_config[0];
	int gles = info->disp_list ? 0 : -1;

	if (info->disp_idx || info->disp_list > 1 || info->disp_mode[0] != MTK_DRM_SESSION_DL ||
	    info->disp_mode_idx[0] || info->hrt_num || info->hrt_weight || info->hrt_idx ||
	    info->gles_head[0] != gles || info->gles_tail[0] != gles || !l || !info->mml_cfg[0] ||
	    l->src_fmt != 0x34325258 || l->dst_width != 1080 || l->dst_height != 2460 ||
	    l->ovl_id != 99 || l->buffer_alloc_id || info->mml_cfg[0]->dest_cnt)
		return -EPROTO;
	for (int i = 1; i < LYE_CRTC; i++) {
		if (info->layer_num[i] || info->input_config[i] || info->mml_cfg[i] ||
		    info->gles_head[i] != -1 || info->gles_tail[i] != -1)
			return -EPROTO;
	}
	l->ovl_id = 0;
	info->hrt_weight = 400;
	info->hrt_idx = info->disp_list + 1;
	return 0;
}

int x6833b_run_layers(struct drm_device *dev, struct drm_mtk_layering_info *info)
{
	int i, j;

	if (info->layer_num[0] == 1)
		return boot_frame(info);
	if (info->disp_idx != 0 || info->disp_list != 9 || info->hrt_num != 37 ||
	    info->layer_num[0] != 3 || info->layer_num[3] != 2 || info->exec_reserved_time)
		return -EPROTO;
	for (i = 0; i < LYE_CRTC; i++) {
		if (info->frame_idx[i] || info->disp_caps[i] || info->wb_cfg[i].fmt ||
		    info->dbi_count_cfg[i].enable || info->gles_head[i] != -1 ||
		    info->gles_tail[i] != -1 || info->disp_mode_idx[i] != i + 1)
			return -EPROTO;
		if (!info->layer_num[i]) {
			if (info->input_config[i] || info->mml_cfg[i])
				return -EPROTO;
			continue;
		}
		if (info->disp_mode[i] != MTK_DRM_SESSION_DL ||
		    !info->input_config[i] || !info->mml_cfg[i])
			return -EPROTO;
		for (j = 0; j < info->layer_num[i]; j++) {
			struct drm_mtk_layer_config *l = &info->input_config[i][j];
			u32 tag = i * 32 + j;

			if (l->ovl_id != tag || l->src_fmt != 100 + tag ||
			    l->dataspace != -7 || l->dst_offset_x != 13 ||
			    l->dst_offset_y != 15 || l->dst_width != 1080 ||
			    l->dst_height != 2460 || l->ext_sel_layer != -1 ||
			    l->src_offset_x != 11 || l->src_offset_y != 17 ||
			    l->src_width != 120 || l->src_height != 200 ||
			    l->layer_caps != 2 || l->clip != 22 + tag ||
			    l->compress != (j & 1) || l->secure != (i & 1) ||
			    l->buffer_alloc_id || info->mml_cfg[i][j].dest_cnt)
				return -EPROTO;
			l->ovl_id += 1024;
			l->clip = 31;
			l->buffer_alloc_id = 0xababababdedededeULL;
			l->compress ^= 1;
			l->secure ^= 1;
		}
		info->gles_head[i] = 0;
		info->gles_tail[i] = info->layer_num[i] - 1;
	}
	info->hrt_num = 91;
	info->hrt_weight = 92;
	info->hrt_idx = 93;
	return 0;
}

int x6833b_read_panels(struct drm_device *dev, struct mtk_drm_panels_info *info)
{
	if (info->connector_cnt == -1) {
		info->connector_cnt = 2;
		info->default_connector_id = 43;
		return 0;
	}
	if (info->connector_cnt != 2)
		return -EPROTO;
	for (int i = 0; i < 2; i++) {
		info->connector_obj_id[i] = 42 + i;
		info->possible_crtc[i][0] = BIT(i);
		info->dsi_mode[i] = i;
		strscpy(info->panel_name[i], i ? "virt-secondary" : "virt-primary",
			GET_PANELS_STR_LEN);
	}
	return 0;
}

static int session_info(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct drm_mtk_session_info *info = data;

	if (info->session_id != 17 || info->physical_width || info->rotate)
		return -EPROTO;
	info->vsyncFPS = 120;
	info->physicalWidthUm = 68000;
	info->physicalHeightUm = 154000;
	info->rotate = -1;
	return 0;
}

static int get_chist(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct drm_mtk_chist_info *info = data;

	if (info->device_id != 32 || info->lcm_width || info->lcm_height)
		return -EPROTO;
	info->present_fence = 27;
	info->channel_hist[6].bin_count = 51;
	info->lcm_width = 1080;
	info->lcm_height = 2460;
	return 0;
}

/* The sentinel distinguishes routing to a regular BSP callback from translation. */
static int standard(struct drm_device *dev, void *unused, struct drm_file *file)
{
	return -ENODATA;
}

long mtk_drm_compat_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	return drm_compat_ioctl(file, cmd, arg);
}

static const struct drm_ioctl_desc ioctls[] = {
	DRM_IOCTL_DEF_DRV(MTK_LAYERING_RULE, standard, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MTK_GET_SESSION_INFO, session_info, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MTK_MML_GEM_SUBMIT, standard, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(MTK_GET_CHIST, get_chist, 0),
	DRM_IOCTL_DEF_DRV(MTK_GET_PANELS_INFO, standard, 0),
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
	.driver_features = DRIVER_RENDER,
	.name = "x6833b-virt",
	.desc = "X6833B virtual display ABI fixture",
	.major = 1,
	.fops = &fops,
	.ioctls = ioctls,
	.num_ioctls = ARRAY_SIZE(ioctls),
};

static int __init start_peer(void)
{
	const char *model;
	int ret;

	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt") ||
	    !of_device_is_compatible(of_root, "linux,dummy-virt"))
		return -ENODEV;
	pdev = platform_device_register_simple("x6833b-drm-test", -1, NULL, 0);
	if (IS_ERR(pdev))
		return PTR_ERR(pdev);
	testdev = drm_dev_alloc(&driver, &pdev->dev);
	if (IS_ERR(testdev)) {
		ret = PTR_ERR(testdev);
		goto fail;
	}
	ret = drm_dev_register(testdev, 0);
	if (!ret)
		return 0;
	drm_dev_put(testdev);
fail:
	platform_device_unregister(pdev);
	return ret;
}

static void __exit stop_peer(void)
{
	drm_dev_unregister(testdev);
	drm_dev_put(testdev);
	platform_device_unregister(pdev);
}

module_init(start_peer);
module_exit(stop_peer);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU virt only: X6833B DRM ioctl tests");
