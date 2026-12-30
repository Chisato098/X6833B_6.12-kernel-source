// SPDX-License-Identifier: GPL-2.0-only
/* X6833B: translate the fixed-width 5.10 picture quality service ABI. */
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <drm/drm_device.h>
#include <drm/drm_drv.h>
#include <drm/drm_file.h>
#include <drm/drm_ioctl.h>
#include <uapi/drm/mediatek_drm.h>
#include "x6833b_drm.h"

struct old_aal_param {
	s32 dre[29], force, gain_limit[33], backlight, silky, partial, latency;
	u32 gain[3];
	u64 dre30_gain;
};

struct old_aal_hist {
	u32 flags;
	s32 backlight, color[2];
	u32 max_hist[2][33];
	s32 partial;
	u32 reserved;
	u64 dre30_hist;
	u32 panel_type;
	s32 strength, ess, dre;
	u32 y_hist[2][33], denominator[2][16];
	s32 width, height, pipes;
	u32 padding;
};

struct pq_route {
	u32 wire;
	u16 type, cmd, size, frame;
};

struct pq_call {
	const struct pq_route *route;
	void __user *arg;
};

static_assert(sizeof(struct old_aal_param) == 288);
static_assert(sizeof(struct old_aal_hist) == 720);
static_assert(offsetof(struct old_aal_hist, dre30_hist) == 288);
static_assert(offsetof(struct DISP_AAL_INITREG, act_win_x_start) == 292);
static_assert(offsetof(struct DISP_AAL_DISPLAY_SIZE, aaloverhead) == 12);
static_assert(offsetof(struct DISP_AAL_PARAM, silky_gain_range) ==
	      offsetof(struct old_aal_param, gain));
static_assert(offsetof(struct DISP_AAL_PARAM, FinalBacklight) == 252);
static_assert(AAL_HIST_BIN == 33 && AAL_DRE_BLK_NUM == 16);

/* Only slots absent from the native table. Both ABIs use the same sizes.
 * No register read/write commands and no engines outside the MT6789 path.
 */
#define ROUTE(slot, wire_type, engine, op, native, frame) \
	[slot] = { DRM_IOWR(DRM_COMMAND_BASE + (slot), wire_type), \
		   MTK_DISP_##engine, PQ_##op, sizeof(native), frame }
#define FRAME(slot, engine, op, type) ROUTE(slot, type, PQ_##engine, op, type, 1)
#define PROXY(slot, engine, op, type) ROUTE(slot, type, PQ_##engine, op, type, 0)

static const struct pq_route x6833b_pq_ops[] = {
	FRAME(0x1d, GAMMA, GAMMA_SET_12BIT_GAMMALUT, struct DISP_GAMMA_12BIT_LUT_T),
	ROUTE(0x1f, u32[32], VIRTUAL_TYPE, VIRTUAL_SET_PROPERTY, u32[32], 0),
	FRAME(0x20, CCORR, CCORR_SET_CCORR, struct DRM_DISP_CCORR_COEF_T),
	PROXY(0x21, CCORR, CCORR_EVENTCTL, u32),
	ROUTE(0x22, u32, VIRTUAL_TYPE, VIRTUAL_GET_IRQ, struct mtk_pq_disp_info, 0),
	FRAME(0x23, GAMMA, GAMMA_SET_GAMMALUT, struct DISP_GAMMA_LUT_T),
	PROXY(0x25, COLOR, COLOR_SET_PQINDEX, struct DISPLAY_PQ_T),
	FRAME(0x26, COLOR, COLOR_SET_COLOR_REG, struct DISPLAY_COLOR_REG),
	PROXY(0x27, COLOR, COLOR_MUTEX_CONTROL, u32),
	ROUTE(0x2a, u32, VIRTUAL_TYPE, VIRTUAL_RELAY_ENGINES, struct mtk_pq_relay_enable, 0),
	PROXY(0x2b, COLOR, COLOR_SET_WINDOW, struct DISP_PQ_WIN_PARAM),
	ROUTE(0x30, u32[73], PQ_AAL, AAL_INIT_REG, struct DISP_AAL_INITREG, 1),
	ROUTE(0x31, struct old_aal_hist, PQ_AAL, AAL_GET_HIST, struct DISP_AAL_HIST, 0),
	ROUTE(0x32, struct old_aal_param, PQ_AAL, AAL_SET_PARAM, struct DISP_AAL_PARAM, 1),
	PROXY(0x33, AAL, AAL_EVENTCTL, u32),
	PROXY(0x34, AAL, AAL_INIT_DRE30, struct DISP_DRE30_INIT),
	ROUTE(0x35, u32[3], PQ_AAL, AAL_GET_SIZE, struct DISP_AAL_DISPLAY_SIZE, 0),
	FRAME(0x43, DITHER, DITHER_SET_DITHER_PARAM, struct DISP_DITHER_PARAM),
	ROUTE(0x49, u32, VIRTUAL_TYPE, VIRTUAL_RELAY_ENGINES, struct mtk_pq_relay_enable, 0),
	PROXY(0x55, CCORR, CCORR_SET_PQ_CAPS, struct mtk_drm_pq_caps_info),
	PROXY(0x58, CCORR, CCORR_AIBLD_CV_MODE, u8),
};

static void export_hist(struct old_aal_hist *out, const struct DISP_AAL_HIST *in)
{
	/* Keep the service's own DRE30 pointer and padding. This panel uses DRE 2.0. */
	out->flags = in->serviceFlags;
	out->backlight = in->backlight;
	out->color[0] = in->aal0_colorHist;
	out->color[1] = in->aal1_colorHist;
	memcpy(out->max_hist[0], in->aal0_maxHist, sizeof(out->max_hist[0]));
	memcpy(out->max_hist[1], in->aal1_maxHist, sizeof(out->max_hist[1]));
	out->partial = in->requestPartial;
	out->panel_type = in->panel_type;
	out->strength = in->essStrengthIndex;
	out->ess = in->ess_enable;
	out->dre = in->dre_enable;
	memcpy(out->y_hist[0], in->aal0_yHist, sizeof(out->y_hist[0]));
	memcpy(out->y_hist[1], in->aal1_yHist, sizeof(out->y_hist[1]));
	memcpy(out->denominator[0], in->MaxHis_denominator_pipe0, sizeof(out->denominator[0]));
	memcpy(out->denominator[1], in->MaxHis_denominator_pipe1, sizeof(out->denominator[1]));
	out->width = in->srcWidth;
	out->height = in->srcHeight;
	out->pipes = in->pipeLineNum;
}

static int prepare_pq(const struct pq_route *route, void *wire, void *native, u32 *trigger)
{
	const u32 *value = wire;

	switch (route->cmd) {
	case PQ_AAL_SET_PARAM: {
		const struct old_aal_param *old = wire;
		struct DISP_AAL_PARAM *param = native;

		if (old->backlight < 0 || old->backlight > 4095)
			return -EINVAL;
		memcpy(param, old, offsetof(struct old_aal_param, gain));
		param->silky_gain_range = 8192;
		memcpy(param->silky_bright_gain, old->gain, sizeof(old->gain));
		if (!old->backlight)
			param->cabc_fltgain_force = 0;
		param->global_curve_trigger = true;
		param->cabc_trigger = true;
		*trigger = old->latency == 33 ? 1 : 2;
		break;
	}
	case PQ_AAL_GET_HIST:
	case PQ_AAL_INIT_DRE30:
	case PQ_AAL_GET_SIZE:
	case PQ_VIRTUAL_GET_IRQ:
		/* Never import a pointer from the service on this DRE 2.0 panel. */
		break;
	case PQ_AAL_EVENTCTL:
	case PQ_CCORR_EVENTCTL:
		*(u32 *)native = !!*value;
		break;
	case PQ_VIRTUAL_RELAY_ENGINES: {
		struct mtk_pq_relay_enable *relay = native;

		relay->enable = !!*value;
		relay->relay_engines = DRM_IOCTL_NR(route->wire) == 0x6a ?
			MTK_DISP_PQ_COLOR_RELAY : MTK_DISP_PQ_GAMMA_RELAY;
		relay->caller = PQ_FEATURE_HAL_FEATURE_SWITCH;
		break;
	}
	case PQ_CCORR_SET_CCORR: {
		const struct DRM_DISP_CCORR_COEF_T *coef = wire;

		if (coef->hw_id != DRM_DISP_CCORR0 ||
		    (coef->silky_bright_flag && (u32)coef->FinalBacklight > 4095))
			return -EINVAL;
		break;
	}
	case PQ_DITHER_SET_DITHER_PARAM:
		if (*(u8 *)wire > 1 || ((struct DISP_DITHER_PARAM *)wire)->mode >= 12)
			return -EINVAL;
		break;
	case PQ_CCORR_AIBLD_CV_MODE:
		if (*(u8 *)wire > 1)
			return -EINVAL;
		break;
	case PQ_CCORR_SET_PQ_CAPS:
		if (((struct mtk_drm_pq_caps_info *)wire)->ccorr_caps.ccorr_linear > 1)
			return -EINVAL;
		break;
	case PQ_AAL_INIT_REG:
		memcpy(native, wire, _IOC_SIZE(route->wire));
		break;
	}
	return 0;
}

static int legacy_pq(struct drm_device *dev, void *data, struct drm_file *file)
{
	const struct pq_call *call = data;
	const struct pq_route *route = call->route;
	size_t size = _IOC_SIZE(route->wire);
	struct mtk_drm_pq_param request = {
		.cmd = (route->type << 16) | route->cmd,
		.size = route->size,
	};
	u32 trigger = route->frame ? 2 : 0;
	void *wire;
	int ret = -EFAULT;

	/* One allocation. Retain an unmodified copy for non-prefix conversions. */
	wire = kzalloc(ALIGN(size, 8) + route->size, GFP_KERNEL);
	if (!wire)
		return -ENOMEM;
	if (copy_from_user(wire, call->arg, size))
		goto out;
	request.data = wire + ALIGN(size, 8);
	if (size == route->size && route->cmd != PQ_AAL_INIT_DRE30)
		memcpy(request.data, wire, size);
	ret = prepare_pq(route, wire, request.data, &trigger);
	if (ret)
		goto out;
	ret = x6833b_pq_apply(dev, file, &request, trigger);
	if (ret)
		goto out;
	if (route->cmd == PQ_AAL_GET_HIST)
		export_hist(wire, request.data);
	else if (route->cmd == PQ_AAL_GET_SIZE) {
		struct DISP_AAL_DISPLAY_SIZE *result = request.data;
		u32 *values = wire;

		values[0] = result->width;
		values[1] = result->height;
		values[2] = result->isdualpipe;
	} else if (route->cmd == PQ_VIRTUAL_GET_IRQ) {
		*(s32 *)wire = ((struct mtk_pq_disp_info *)request.data)->backlight;
	}
	if (copy_to_user(call->arg, wire, size))
		ret = -EFAULT;
	else if (route->cmd == PQ_AAL_SET_PARAM)
		pr_info_once("[DISP] X6833B legacy AAL: received 5.10 backlight parameters\n");
out:
	kfree(wire);
	return ret;
}

long x6833b_pq_ioctl(struct file *file, unsigned int cmd, void __user *arg)
{
	struct drm_file *priv = file->private_data;
	const struct drm_driver *driver = priv->minor->dev->driver;
	u32 nr = DRM_IOCTL_NR(cmd) - DRM_COMMAND_BASE;
	struct pq_call call = { .arg = arg };
	unsigned int index;

	if (nr >= ARRAY_SIZE(x6833b_pq_ops) || !x6833b_pq_ops[nr].wire)
		return -ENOIOCTLCMD;
	call.route = &x6833b_pq_ops[nr];
	if (cmd != call.route->wire)
		return -EINVAL;
	index = call.route->frame ? DRM_MTK_PQ_FRAME_CONFIG : DRM_MTK_PQ_PROXY_IOCTL;
	if (index >= driver->num_ioctls || !driver->ioctls[index].func)
		return -EINVAL;
	return drm_ioctl_kernel(file, legacy_pq, &call, driver->ioctls[index].flags);
}
