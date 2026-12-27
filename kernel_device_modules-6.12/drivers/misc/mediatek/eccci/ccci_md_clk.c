// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2019 MediaTek Inc.
 * Adapted from drivers/misc/mediatek/eccci/ccci_md_clk.c, Infinix MT6877
 * 1da0ffb7b0e928c9423024fa28db7fcdfee327a3.
 */

#include <linux/clk.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <mt-plat/mtk_ccci_common.h>

static int md_clk_probe(struct platform_device *pdev)
{
	static const char * const names[] = {
		"infra-aes-bclk-md", "infra-temp-share-md",
	};
	struct device *dev = &pdev->dev;
	struct clk *clk;
	unsigned int i;

	/* V908 enables the first present clock, in this order. */
	for (i = 0; i < ARRAY_SIZE(names); i++) {
		if (of_property_match_string(dev->of_node, "clock-names", names[i]) < 0)
			continue;

		clk = devm_clk_get_enabled(dev, names[i]);
		if (IS_ERR(clk))
			return dev_err_probe(dev, PTR_ERR(clk), "cannot enable %s\n", names[i]);

		ccci_dump_write(CCCI_DUMP_NORMAL, CCCI_DUMP_TIME_FLAG,
				"[0]ccci_md_clk: enabled %s\n", names[i]);
		return 0;
	}

	return dev_err_probe(dev, -ENOENT, "no MD clock specified\n");
}

static const struct of_device_id md_clk_of_ids[] = {
	{ .compatible = "mediatek,ccci_md_clk" },
	{}
};

static struct platform_driver md_clk_driver = {
	.probe = md_clk_probe,
	.driver = {
		.name = "ccci_md_clk",
		.of_match_table = md_clk_of_ids,
	},
};
module_platform_driver(md_clk_driver);

MODULE_DESCRIPTION("MediaTek CCCI modem always-on clock");
MODULE_LICENSE("GPL");
