// SPDX-License-Identifier: GPL-2.0-only
/* Diskless virt only. Enter through the same device context as V4L2 open. */
#include <linux/module.h>
#include <linux/of_platform.h>
#ifdef PROBE_DEC
#include "vdec_drv_if.h"
#define formats mtk_vdec_formats
#define sizes mtk_vdec_framesizes
#define start_ctx vdec_if_dev_ctx_init
#define get_param vdec_if_get_param
#define FORMAT_TYPE MTK_FMT_DEC
#else
#include "venc_drv_if.h"
#define formats mtk_venc_formats
#define sizes mtk_venc_framesizes
#define start_ctx venc_if_dev_ctx_init
#define get_param venc_if_get_param
#define FORMAT_TYPE MTK_FMT_ENC
#endif

static struct mtk_vcodec_dev codec;

static int start(void)
{
	struct device_node *node;
	struct platform_device *pdev;

	if (!of_machine_is_compatible("linux,dummy-virt"))
		return -ENODEV;
	node = of_find_node_by_path("/vcu-test");
	pdev = node && of_property_read_bool(node, "x6833b,lab-ipi") ?
		of_find_device_by_node(node) : NULL;
	of_node_put(node);
	if (!pdev || !platform_get_drvdata(pdev) || !VCU_FPTR(vcu_ipi_send))
		return -ENODEV;
	codec.plat_dev = pdev;
	codec.vcu_plat_dev = pdev;
	codec.platform = "mt6789";
	codec.id_counter = 12 + FORMAT_TYPE;
	INIT_LIST_HEAD(&codec.ctx_list);
	mutex_init(&codec.ctx_mutex);
	mutex_init(&codec.dev_mutex);
	mutex_init(&codec.cap_mutex);
	return start_ctx(&codec);
}

static int check_table(bool frame_sizes)
{
	int last = ARRAY_SIZE(formats) - 1;
	int i;

	if (frame_sizes) {
		for (i = 0; i <= last; i++) {
			struct mtk_codec_framesizes row = { .fourcc = V4L2_PIX_FMT_H264,
				.profile = 7 + i, .level = 31 + i,
				.stepwise = { 64, 2048 + 16 * i, 16, 64, 1088 + 16 * i, 16 } };

			if (memcmp(&sizes[i], &row, sizeof(row)))
				return -EBADMSG;
		}
	} else {
		for (i = 0; i <= last; i++) {
			struct mtk_video_fmt row = i % 2 ?
				(struct mtk_video_fmt){ V4L2_PIX_FMT_NV12M, MTK_FMT_FRAME, 2 } :
				(struct mtk_video_fmt){ V4L2_PIX_FMT_H264, FORMAT_TYPE, 1 };

			if (memcmp(&formats[i], &row, sizeof(row)))
				return -EBADMSG;
		}
	}
	return 0;
}

/* The optional Android service supplies its own table, independent of
 * the synthetic boundary patterns. Check both compressed and raw formats
 * and a usable AVC frame-size range, without requiring a specific order.
 */
static int check_service(bool frame_sizes)
{
	unsigned int avc = 0, raw = 0, rows = 0;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(formats); i++) {
		if (frame_sizes) {
			const struct v4l2_frmsize_stepwise *s = &sizes[i].stepwise;

			if (!sizes[i].fourcc)
				continue;
			if (sizes[i].reserved || s->min_width > s->max_width ||
			    s->min_height > s->max_height)
				return -EBADMSG;
			if (sizes[i].fourcc == V4L2_PIX_FMT_H264 &&
			    s->max_width >= 1280 && s->max_height >= 720)
				avc++;
		} else {
			if (!formats[i].fourcc)
				continue;
			if (formats[i].reserved || formats[i].num_planes > VIDEO_MAX_PLANES)
				return -EBADMSG;
			if (formats[i].fourcc == V4L2_PIX_FMT_H264 && formats[i].type == FORMAT_TYPE)
				avc++;
			if (formats[i].type == MTK_FMT_FRAME)
				raw++;
		}
		rows++;
	}
	pr_info("CODEC_SERVICE:enc=%u sizes=%u rows=%u avc=%u raw=%u\n",
		FORMAT_TYPE == MTK_FMT_ENC, frame_sizes, rows, avc, raw);
	return avc && (frame_sizes || raw) ? 0 : -EBADMSG;
}

#ifdef X6833B_VCU_IPI
/* Model a query built before INIT but handed to the transport after a
 * different ABI was selected. These fixed commands exist only on virt.
 */
static int stale_query(bool legacy)
{
#ifdef PROBE_DEC
	const unsigned int id = IPI_VDEC_COMMON;
	u32 msg[10] = { legacy ? 0xa006 : 0xa100, 13, legacy ? 8 : 13, 0, legacy ? 13 : 0 };
	unsigned int len = legacy ? 32 : sizeof(msg);
#else
	const unsigned int id = IPI_VENC_COMMON;
	u32 msg[10] = { legacy ? 0x1004 : 0x1100, legacy ? 0 : 14, 14 };
	unsigned int len = legacy ? 24 : sizeof(msg);
#endif

	if ((VCU_FPTR(vcu_compare_version)(codec.vcu_plat_dev, MTK_VCU_IPI_VERSION) < 0) == legacy)
		return -EINVAL;
	return VCU_FPTR(vcu_ipi_send)(codec.vcu_plat_dev, id, msg, len, &codec);
}
#endif

static int request(const char *val, const struct kernel_param *kp)
{
	unsigned int id;
	bool service;
	int ret;

	if (kstrtouint(val, 10, &id) || id > 7)
		return -EINVAL;
	if (!codec.dev_ctx.drv_handle) {
		ret = start();
		if (ret)
			return ret;
	}
#ifdef X6833B_VCU_IPI
	if (id >= 6)
		return stale_query(id == 7);
	/* A mapping can precede the daemon INIT. Never issue a query or touch
	 * the tables until the service has selected the 5.10 protocol.
	 */
	if (id == 5)
		return VCU_FPTR(vcu_compare_version)(codec.vcu_plat_dev,
			MTK_VCU_IPI_VERSION) < 0 ? 0 : -EAGAIN;
#else
	if (id >= 5)
		return -EINVAL;
#endif
	service = id >= 3;
	if (service)
		id -= 3;
	mutex_lock(&codec.dev_mutex);
	if (id == 2) {
#ifdef PROBE_DEC
		struct mtk_video_frame_frameintervals intervals = {};

		ret = get_param(&codec.dev_ctx, GET_PARAM_VDEC_CAP_FRAMEINTERVALS, &intervals);
#else
		struct mtk_codec_capability caps = { 37, 42, 9 };

		ret = get_param(&codec.dev_ctx, GET_PARAM_VENC_CAP_COMMON, &caps);
		if (!ret && (caps.max_b || caps.max_temporal_layer || caps.support_adab))
			ret = -EBADMSG;
#endif
		goto done;
	}
	if (id)
		memset(sizes, 0, sizeof(sizes));
	else
		memset(formats, 0, sizeof(formats));
	ret = get_param(&codec.dev_ctx, id, id ? (void *)sizes : (void *)formats);
	if (!ret)
		ret = service ? check_service(id) : check_table(id);
	else {
		/* An error cannot publish even one partial row. */
		const u8 *data = id ? (void *)sizes : (void *)formats;
		unsigned int len = id ? sizeof(sizes) : sizeof(formats);

		for (unsigned int i = 0; i < len; i++)
			if (data[i])
				ret = -EBADMSG;
	}
done:
	mutex_unlock(&codec.dev_mutex);
	return ret;
}

/* Registration and the device context last until the guest powers off. */
static const struct kernel_param_ops request_ops = { .set = request };
module_param_cb(query, &request_ops, NULL, 0200);
