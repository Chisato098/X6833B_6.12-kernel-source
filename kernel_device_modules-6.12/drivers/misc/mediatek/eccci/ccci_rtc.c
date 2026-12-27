// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2019 MediaTek Inc.
 * Adapted from drivers/misc/mediatek/eccci/ccci_rtc.c, Infinix MT6877
 * 1da0ffb7b0e928c9423024fa28db7fcdfee327a3.
 */

#include <linux/atomic.h>
#include <linux/module.h>
#include <linux/nvmem-consumer.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <mt-plat/mtk_ccci_common.h>

#include "ccci_rtc.h"

/* A single global consumer API, with all 256 raw byte values valid. */
static atomic_t crystal = ATOMIC_INIT(-1);

int mtk_crystal_exist_status(void)
{
	int value = atomic_read(&crystal);

	return value < 0 ? 0 : value;
}
EXPORT_SYMBOL(mtk_crystal_exist_status);

static int ccci_rtc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct nvmem_cell *cell;
	size_t len;
	u8 *buf;
	int value;

	cell = nvmem_cell_get(dev, "external-32k");
	if (IS_ERR(cell))
		return dev_err_probe(dev, PTR_ERR(cell), "missing external-32k cell\n");

	buf = nvmem_cell_read(cell, &len);
	nvmem_cell_put(cell);
	if (IS_ERR(buf))
		return dev_err_probe(dev, PTR_ERR(buf), "external-32k read failed\n");
	if (!len) {
		kfree(buf);
		return -ENODATA;
	}

	value = buf[0];
	kfree(buf);
	if (atomic_cmpxchg(&crystal, -1, value) != -1)
		return -EBUSY;

	ccci_dump_write(CCCI_DUMP_NORMAL, CCCI_DUMP_TIME_FLAG,
			"[0]ccci_rtc: external-32k = %d\n", value);
	return 0;
}

static void ccci_rtc_remove(struct platform_device *pdev)
{
	atomic_set(&crystal, -1);
}

static const struct of_device_id ccci_rtc_of_ids[] = {
	{ .compatible = "mediatek,md_ccci_rtc" },
	{}
};

static struct platform_driver ccci_rtc_driver = {
	.probe = ccci_rtc_probe,
	.remove = ccci_rtc_remove,
	.driver = {
		.name = "md_ccci_rtc",
		.of_match_table = ccci_rtc_of_ids,
	},
};
module_platform_driver(ccci_rtc_driver);

MODULE_DESCRIPTION("MediaTek CCCI external 32 kHz crystal status");
MODULE_LICENSE("GPL");
