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

static int check_aal(struct mtk_drm_pq_param *request, unsigned int trigger)
{
	struct DISP_AAL_INITREG *init = request->data;
	struct DISP_AAL_HIST *hist = request->data;
	struct DISP_AAL_DISPLAY_SIZE *size = request->data;
	struct DISP_AAL_PARAM *param = request->data;
	int i;

	switch (request->cmd & 0xffff) {
	case PQ_AAL_INIT_REG:
		if (request->size != 348 || trigger != 2 || init->dre_map_bypass != 1 ||
		    init->cabc_gainlmt[32] != 191 || init->last_tile_y_flag != 0x123 ||
		    init->act_win_x_start || init->aal_gtm_entry_mode_switch)
			return -EPROTO;
		break;
	case PQ_AAL_GET_HIST:
		if (request->size != 2176 || trigger || hist->dre30_hist)
			return -EPROTO;
		hist->serviceFlags = 3;
		hist->backlight = 3071;
		hist->panel_nits = 517;
		hist->aal0_colorHist = -13;
		hist->aal1_colorHist = 14;
		hist->requestPartial = 1;
		hist->panel_type = 2;
		hist->essStrengthIndex = 5;
		hist->ess_enable = 1;
		hist->dre_enable = 0;
		hist->srcWidth = 1080;
		hist->srcHeight = 2460;
		hist->pipeLineNum = 1;
		hist->fps = 120;
		for (i = 0; i < 33; i++) {
			hist->aal0_maxHist[i] = 100 + i;
			hist->aal1_maxHist[i] = 200 + i;
			hist->aal0_yHist[i] = 300 + i;
			hist->aal1_yHist[i] = 400 + i;
			hist->mdp_aal0_maxHist[i] = 77;
			hist->aal1_maxHist_High[i] = 78;
		}
		for (i = 0; i < 16; i++) {
			hist->MaxHis_denominator_pipe0[i] = 500 + i;
			hist->MaxHis_denominator_pipe1[i] = 600 + i;
		}
		break;
	case PQ_AAL_SET_PARAM:
		if (request->size != 816 || !param->global_curve_trigger || !param->cabc_trigger ||
		    param->local_curve_trigger || param->dre30_gain ||
		    param->silky_gain_range != 8192 ||
		    param->silky_bright_gain[0] != 4096 || param->silky_bright_gain[1] != 6501 ||
		    param->silky_bright_gain[2] != 8192 || param->DREGainFltStatus[28] != 432 ||
		    param->cabc_gainlmt[32] != 191 || param->allowPartial != 1 ||
		    param->cabc_fltgain_force != (param->FinalBacklight ? 851 : 0) ||
		    trigger != (param->refreshLatency == 33 ? 1 : 2))
			return -EPROTO;
		break;
	case PQ_AAL_EVENTCTL:
		if (trigger || request->size != 4 || *(u32 *)request->data > 1)
			return -EPROTO;
		break;
	case PQ_AAL_INIT_DRE30:
		if (trigger || request->size != 8 || *(u64 *)request->data)
			return -EPROTO;
		break;
	case PQ_AAL_GET_SIZE:
		if (trigger || request->size != 16 || size->width)
			return -EPROTO;
		size->width = 1080;
		size->height = 2460;
		size->isdualpipe = false;
		size->aaloverhead = 57;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

int x6833b_pq_apply(struct drm_device *dev, struct drm_file *file,
		    struct mtk_drm_pq_param *request, unsigned int trigger)
{
	static const struct {
		u16 type, cmd, size, trigger;
	} commands[] = {
		{4, 101, 8196, 2}, {10, 900, 128, 0}, {2, 402, 60, 2}, {2, 400, 4, 0},
		{10, 60701, 12, 0}, {4, 100, 2052, 2}, {0, 302, 13536, 0}, {0, 306, 1504, 2},
		{0, 300, 4, 0}, {10, 902, 12, 0}, {0, 307, 20, 0}, {1, 700, 8, 2},
		{2, 404, 12, 0}, {2, 403, 1, 0},
	};
	struct mtk_pq_relay_enable *relay = request->data;
	struct mtk_pq_disp_info *irq = request->data;
	u32 cmd = request->cmd & 0xffff;
	u8 *bytes = request->data;
	int i;

	if (request->cmd >> 16 == MTK_DISP_PQ_AAL)
		return check_aal(request, trigger);
	for (i = 0; i < ARRAY_SIZE(commands); i++)
		if (commands[i].cmd == cmd)
			break;
	if (i == ARRAY_SIZE(commands) || commands[i].type != request->cmd >> 16 ||
	    commands[i].size != request->size || commands[i].trigger != trigger)
		return -EPROTO;
	switch (cmd) {
	case PQ_VIRTUAL_GET_IRQ:
		irq->backlight = 1789;
		irq->fps = 120;
		irq->panel_nits = 384;
		break;
	case PQ_VIRTUAL_RELAY_ENGINES:
		if (relay->wait_hw_config_done || relay->caller != PQ_FEATURE_HAL_FEATURE_SWITCH ||
		    relay->relay_engines != (relay->enable ? 1 : 0x40))
			return -EPROTO;
		break;
	case PQ_GAMMA_SET_12BIT_GAMMALUT:
	case PQ_GAMMA_SET_GAMMALUT:
	case PQ_COLOR_SET_COLOR_REG:
	case PQ_COLOR_SET_PQINDEX:
		if (bytes[request->size - 1] != 0x71 || bytes[4] != 0xd9)
			return -EPROTO;
		break;
	}
	return 0;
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
	DRM_IOCTL_DEF_DRV(MTK_PQ_FRAME_CONFIG, standard, 0),
	DRM_IOCTL_DEF_DRV(MTK_PQ_PROXY_IOCTL, standard, 0),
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
