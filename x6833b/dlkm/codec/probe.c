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

static int request(const char *val, const struct kernel_param *kp)
{
	unsigned int id;
	int ret;

	if (kstrtouint(val, 10, &id) || id > 1)
		return -EINVAL;
	if (!codec.dev_ctx.drv_handle) {
		ret = start();
		if (ret)
			return ret;
	}
	mutex_lock(&codec.dev_mutex);
	if (id)
		memset(sizes, 0, sizeof(sizes));
	else
		memset(formats, 0, sizeof(formats));
	ret = get_param(&codec.dev_ctx, id, id ? (void *)sizes : (void *)formats);
	if (!ret)
		ret = check_table(id);
	mutex_unlock(&codec.dev_mutex);
	return ret;
}

/* Registration and the device context last until the guest powers off. */
static const struct kernel_param_ops request_ops = { .set = request };
module_param_cb(query, &request_ops, NULL, 0200);
