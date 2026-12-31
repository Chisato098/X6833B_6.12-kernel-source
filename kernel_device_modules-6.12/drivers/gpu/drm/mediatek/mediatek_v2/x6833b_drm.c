// SPDX-License-Identifier: GPL-2.0-only
/* X6833B 5.10 HWC wire formats. Selected only in the separate MT6789 build. */
#include <linux/compat.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <drm/drm_device.h>
#include <drm/drm_drv.h>
#include <drm/drm_file.h>
#include <drm/drm_ioctl.h>
#include <uapi/drm/mediatek_drm.h>
#include "mtk-mml.h"
#include "x6833b_drm.h"

/* The TEST9 overlay has four display slots and no primary MML. Use the
 * board's MAX_LAYER_NR as a conservative per-display limit for this trial.
 */
#define LEGACY_MAX_LAYERS 20
#define LEGACY_MML_BITS (MTK_MML_OVL_LAYER | MTK_MML_DISP_DIRECT_LINK_LAYER | \
			 MTK_MML_DISP_DIRECT_DECOUPLE_LAYER | MTK_MML_DISP_DECOUPLE_LAYER | \
			 MTK_MML_DISP_MDP_LAYER | MTK_MML_DISP_DECOUPLE2_LAYER)

struct old_layer {
	/* ovl_id through clip are identical. buffer_alloc_id is new in 6.12. */
	u32 prefix[14];
	u8 compress, secure;
	u16 padding;
};

struct old_fields {
	s32 mode[4], mode_idx[4], count[4], head[4], tail[4];
	s32 hrt_num;
	u32 disp_idx, disp_list;
	s32 res_idx;
	u32 hrt_weight, hrt_idx;
};

struct old_layers64 {
	u64 input[4];
	struct old_fields fields;
	u64 mml[4];
};

struct old_layers32 {
	u32 input[4];
	struct old_fields fields;
	u32 mml[4];
};

struct old_panels64 {
	s32 count, default_id;
	u64 ids, names, panel_ids;
};

struct old_panels32 {
	s32 count, default_id;
	u32 ids, names, panel_ids;
};

struct old_request {
	void __user *arg;
	bool compat;
};

#define OLD_CMD(name, type) DRM_IOWR(DRM_COMMAND_BASE + DRM_MTK_##name, type)
static_assert(OLD_CMD(LAYERING_RULE, struct old_layers64) == 0xc0a86445);
static_assert(OLD_CMD(LAYERING_RULE, struct old_layers32) == 0xc0886445);
static_assert(OLD_CMD(GET_PANELS_INFO, struct old_panels64) == 0xc020649a);
static_assert(OLD_CMD(GET_PANELS_INFO, struct old_panels32) == 0xc014649a);
static_assert(offsetof(struct old_layers64, mml) == 136);
static_assert(offsetof(struct old_layers32, mml) == 120);
static_assert(sizeof(struct old_layer) == 60 && LYE_CRTC == 4);
static_assert(offsetof(struct drm_mtk_layer_config, clip) == 52);
static_assert(offsetof(struct drm_mtk_layer_config, buffer_alloc_id) == 56);
static_assert(offsetof(struct drm_mtk_layer_config, compress) == 64);
static_assert(sizeof(struct drm_mtk_layer_config) == 72);
static_assert(sizeof(struct drm_mtk_layering_info) == 368);
static_assert(sizeof(struct mml_frame_info) == 360);
static_assert(sizeof(struct mtk_drm_panels_info) == 48 && GET_PANELS_STR_LEN == 64);
/* These two are pure prefix extensions. Let drm_ioctl() zero-pad them. */
static_assert(offsetof(struct drm_mtk_session_info, physical_width) == 16);
static_assert(offsetof(struct drm_mtk_chist_info, lcm_width) == 7268);

static int validate_fields(const struct old_fields *f)
{
	int i;

	if (f->disp_idx >= LYE_CRTC || f->disp_list & ~GENMASK(LYE_CRTC - 1, 0) ||
	    f->res_idx || f->hrt_weight || f->hrt_idx)
		return -EINVAL;
	for (i = 0; i < LYE_CRTC; i++) {
		int n = f->count[i];

		if (n < 0 || n > LEGACY_MAX_LAYERS || f->mode[i] < 0 ||
		    f->mode[i] >= MTK_DRM_SESSION_NUM || (n && f->mode_idx[i] < 0))
			return -EINVAL;
		/* HiOS leaves unused slots zeroed. Stock checks the upper
		 * bound only for nonempty displays. Accept the two known
		 * empty encodings without relaxing any active layer bounds.
		 */
		if (!n && !f->head[i] && !f->tail[i])
			continue;
		if (f->head[i] == -1 && f->tail[i] == -1)
			continue;
		if (f->head[i] < 0 || f->tail[i] < f->head[i] || f->tail[i] >= n)
			return -EINVAL;
	}
	return 0;
}

static int import_layers(struct drm_mtk_layering_info *info, int i,
			 struct old_layer __user *input)
{
	int j, n = info->layer_num[i];

	if (!n)
		return 0;
	if (!input || !access_ok(input, array_size(n, sizeof(*input))))
		return -EFAULT;
	info->input_config[i] = kcalloc(n, sizeof(*info->input_config[i]), GFP_KERNEL);
	info->mml_cfg[i] = kcalloc(n, sizeof(*info->mml_cfg[i]), GFP_KERNEL);
	if (!info->input_config[i] || !info->mml_cfg[i])
		return -ENOMEM;
	for (j = 0; j < n; j++) {
		struct drm_mtk_layer_config *layer = &info->input_config[i][j];
		struct old_layer old;

		if (copy_from_user(&old, &input[j], sizeof(old)))
			return -EFAULT;
		memcpy(layer, &old, sizeof(old.prefix));
		layer->compress = old.compress;
		layer->secure = old.secure;
		/* The disabled MML engine must not consume a 288-byte legacy
		 * frame as a 360-byte frame. Never follow the unused mml pointers.
		 */
		if (layer->layer_caps & LEGACY_MML_BITS)
			return -EOPNOTSUPP;
	}
	return 0;
}

static int old_layering(struct drm_device *dev, void *data, struct drm_file *file)
{
	const struct old_request *req = data;
	union {
		struct old_layers64 native;
		struct old_layers32 compat;
	} wire;
	struct old_fields *f = req->compat ? &wire.compat.fields : &wire.native.fields;
	size_t size = req->compat ? sizeof(wire.compat) : sizeof(wire.native);
	struct old_layer __user *input[LYE_CRTC];
	struct drm_mtk_layering_info info = {};
	int i, j, ret;

	if (copy_from_user(&wire, req->arg, size))
		return -EFAULT;
	ret = validate_fields(f);
	if (ret)
		return ret;
	info.disp_idx = f->disp_idx;
	info.disp_list = f->disp_list;
	info.hrt_num = f->hrt_num;
	for (i = 0; i < LYE_CRTC; i++) {
		input[i] = req->compat ? compat_ptr(wire.compat.input[i]) :
			u64_to_user_ptr(wire.native.input[i]);
		info.disp_mode[i] = f->mode[i];
		info.disp_mode_idx[i] = f->mode_idx[i];
		info.layer_num[i] = f->count[i];
		/* 6.12 requires an absent GLES range for every empty slot. */
		info.gles_head[i] = f->count[i] ? f->head[i] : -1;
		info.gles_tail[i] = f->count[i] ? f->tail[i] : -1;
		ret = import_layers(&info, i, input[i]);
		if (ret)
			goto out;
	}
	ret = x6833b_run_layers(dev, &info);
	if (ret)
		goto out;
	/* Preserve empty slots, pointers and counts, including the unused mml array. */
	for (i = 0; i < LYE_CRTC; i++) {
		if (!f->count[i])
			continue;
		f->head[i] = info.gles_head[i];
		f->tail[i] = info.gles_tail[i];
		for (j = 0; j < f->count[i]; j++) {
			struct drm_mtk_layer_config *layer = &info.input_config[i][j];
			struct old_layer old = {};

			memcpy(&old, layer, sizeof(old.prefix));
			old.compress = layer->compress;
			old.secure = layer->secure;
			if (copy_to_user(&input[i][j], &old, sizeof(old))) {
				ret = -EFAULT;
				goto out;
			}
		}
	}
	f->hrt_num = info.hrt_num;
	f->hrt_weight = info.hrt_weight;
	f->hrt_idx = info.hrt_idx;
	if (copy_to_user(req->arg, &wire, size))
		ret = -EFAULT;
	else
		pr_info_once("[DISP] X6833B HRT: legacy bytes=%zu primary=%d idx=%u weight=%u\n",
			     size, f->count[0], info.hrt_idx, info.hrt_weight);
out:
	for (i = 0; i < LYE_CRTC; i++) {
		kfree(info.input_config[i]);
		kfree(info.mml_cfg[i]);
	}
	return ret;
}

static int old_panels(struct drm_device *dev, void *data, struct drm_file *file)
{
	const struct old_request *req = data;
	union {
		struct old_panels64 native;
		struct old_panels32 compat;
	} wire;
	union {
		u64 native[MTK_PANEL_NUM];
		u32 compat[MTK_PANEL_NUM];
	} names;
	struct mtk_drm_panels_info ctx = { .connector_cnt = -1 };
	char storage[MTK_PANEL_NUM][GET_PANELS_STR_LEN] = {};
	char *panel[MTK_PANEL_NUM];
	u32 ids[MTK_PANEL_NUM] = {}, modes[MTK_PANEL_NUM] = {};
	u32 masks[MTK_PANEL_NUM] = {}, *crtc[MTK_PANEL_NUM];
	void __user *ids_user, *names_user;
	size_t size = req->compat ? sizeof(wire.compat) : sizeof(wire.native);
	int count, i, ret;

	if (copy_from_user(&wire, req->arg, size))
		return -EFAULT;
	count = req->compat ? wire.compat.count : wire.native.count;
	if (count != -1 && (count < 1 || count > MTK_PANEL_NUM))
		return -EINVAL;
	ret = x6833b_read_panels(dev, &ctx);
	if (ret)
		return ret;
	if (ctx.connector_cnt < 0 || ctx.connector_cnt > MTK_PANEL_NUM)
		return -EOVERFLOW;
	if (count == -1) {
		if (req->compat) {
			wire.compat.count = ctx.connector_cnt;
			wire.compat.default_id = ctx.default_connector_id;
		} else {
			wire.native.count = ctx.connector_cnt;
			wire.native.default_id = ctx.default_connector_id;
		}
		return copy_to_user(req->arg, &wire, size) ? -EFAULT : 0;
	}
	if (count != ctx.connector_cnt)
		return -EAGAIN;
	ids_user = req->compat ? compat_ptr(wire.compat.ids) : u64_to_user_ptr(wire.native.ids);
	names_user = req->compat ? compat_ptr(wire.compat.names) : u64_to_user_ptr(wire.native.names);
	if (copy_from_user(&names, names_user, count * (req->compat ? sizeof(u32) : sizeof(u64))))
		return -EFAULT;
	for (i = 0; i < count; i++) {
		panel[i] = storage[i];
		crtc[i] = &masks[i];
	}
	ctx.connector_obj_id = ids;
	ctx.panel_name = panel;
	ctx.possible_crtc = crtc;
	ctx.dsi_mode = modes;
	ret = x6833b_read_panels(dev, &ctx);
	if (ret)
		return ret;
	for (i = 0; i < count; i++) {
		void __user *name = req->compat ? compat_ptr(names.compat[i]) :
			u64_to_user_ptr(names.native[i]);

		if (!ids[i] || !storage[i][0])
			return -EAGAIN;
		if (copy_to_user(name, storage[i], sizeof(storage[i])))
			return -EFAULT;
	}
	/* Stock only returns connector IDs and names. panel_ids is reserved. */
	return copy_to_user(ids_user, ids, count * sizeof(ids[0])) ? -EFAULT : 0;
}

long x6833b_drm_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct drm_file *priv = file->private_data;
	const struct drm_driver *driver = priv->minor->dev->driver;
	bool compat = in_compat_syscall();
	struct old_request req = {
		.arg = compat ? compat_ptr(arg) : (void __user *)arg,
		.compat = compat,
	};
	drm_ioctl_t *fn;
	unsigned int index;
	long ret;

	if (DRM_IOCTL_TYPE(cmd) != DRM_IOCTL_BASE)
		return -ENOTTY;
	switch (DRM_IOCTL_NR(cmd)) {
	case DRM_COMMAND_BASE + DRM_MTK_LAYERING_RULE:
		/* 168 bytes means stock on ARM64 and BSP on ARM32. */
		if (cmd == (compat ? OLD_CMD(LAYERING_RULE, struct old_layers32) :
				    OLD_CMD(LAYERING_RULE, struct old_layers64))) {
			index = DRM_MTK_LAYERING_RULE;
			fn = old_layering;
			break;
		}
		if (compat ? (cmd != OLD_CMD(LAYERING_RULE, u8[168]) &&
			      cmd != OLD_CMD(LAYERING_RULE, u8[332])) :
			     cmd != DRM_IOCTL_MTK_LAYERING_RULE) {
			pr_warn_ratelimited("[DISP] X6833B HRT: unknown cmd=%#x compat=%d\n",
					    cmd, compat);
			return -EINVAL;
		}
		goto standard;
	case DRM_COMMAND_BASE + DRM_MTK_GET_PANELS_INFO:
		if (cmd == (compat ? OLD_CMD(GET_PANELS_INFO, struct old_panels32) :
				    OLD_CMD(GET_PANELS_INFO, struct old_panels64))) {
			index = DRM_MTK_GET_PANELS_INFO;
			fn = old_panels;
			break;
		}
		if (compat || cmd != DRM_IOCTL_MTK_GET_PANELS_INFO)
			return -EINVAL;
		goto standard;
	case DRM_COMMAND_BASE + DRM_MTK_MML_GEM_SUBMIT:
		/* No primary MML on stock. Do not reinterpret the old buffers. */
		if (cmd != DRM_IOCTL_MTK_MML_GEM_SUBMIT)
			return -EINVAL;
		goto standard;
	default:
		if (DRM_IOCTL_NR(cmd) >= DRM_COMMAND_BASE + 0x1d &&
		    DRM_IOCTL_NR(cmd) <= DRM_COMMAND_BASE + 0x58) {
			ret = x6833b_pq_ioctl(file, cmd, req.arg);
			if (ret != -ENOIOCTLCMD)
				return ret;
		}
		goto standard;
	}
	if (index >= driver->num_ioctls || !driver->ioctls[index].func)
		return -EINVAL;
	/* Preserve unplug, process owner, authentication and render-node checks.
	 * No user pointer is accessed before drm_ioctl_kernel() grants access.
	 */
	ret = drm_ioctl_kernel(file, fn, &req, driver->ioctls[index].flags);
	if (ret && ret != -EACCES)
		pr_warn_ratelimited("[DISP] X6833B legacy cmd=%#x status=%ld\n", cmd, ret);
	return ret;

standard:
	ret = compat ? mtk_drm_compat_ioctl(file, cmd, arg) : drm_ioctl(file, cmd, arg);
	if (ret && (cmd == DRM_IOCTL_MODE_ATOMIC || cmd == DRM_IOCTL_MODE_ADDFB2))
		pr_warn_ratelimited("[DISP] X6833B %s error=%ld compat=%d\n",
				    cmd == DRM_IOCTL_MODE_ATOMIC ? "atomic commit" : "addfb2",
				    ret, compat);
	return ret;
}
