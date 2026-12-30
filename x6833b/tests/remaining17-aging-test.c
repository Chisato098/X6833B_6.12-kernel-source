// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the real aging export with a marked virtual platform and RAM data. */
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include "tran_battery_aging.h"
#include "tran_gauge_sample.h"

static struct platform_device *pdev;
static int snapshot(void *data, struct tran_aging_snapshot *sample)
{
	int fg;

	sample->plug_times = 37;
	sample->charger_type = 0;
	return tran_gauge_units(5000000, 0, &sample->qmax, &fg);
}

static struct tran_aging_source source = {
	.owner = THIS_MODULE,
	.snapshot = snapshot,
};

static int __init aging_test_init(void)
{
	struct device_node *np;
	const char *model;
	int ret, i;

	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt"))
		return -EPERM;
	np = of_find_node_by_path("/remaining17-fixture");
	if (!np)
		return -EPERM;
	of_node_put(np);
	pdev = platform_device_register_simple("tran_battery_aging", PLATFORM_DEVID_NONE, NULL, 0);
	if (IS_ERR(pdev))
		return PTR_ERR(pdev);
	source.dev = &pdev->dev;
	ret = tran_aging_register_source(&source);
	if (ret)
		goto fail;
	if (tran_aging_register_source(&source) != -EBUSY) {
		ret = -EINVAL;
		tran_aging_unregister_source(&source);
		goto fail;
	}
	/* 61 one-percent declines at 450 deci-mAh: floor(27450*1000/4900/6). */
	for (i = 0; i <= 61; i++)
		battery_fg_aging(25, 90 - i, -450 * i);
	return 0;
fail:
	platform_device_unregister(pdev);
	return ret;
}

static void __exit aging_test_exit(void)
{
	tran_aging_unregister_source(&source);
	platform_device_unregister(pdev);
}
module_init(aging_test_init);
module_exit(aging_test_exit);
MODULE_LICENSE("GPL");
