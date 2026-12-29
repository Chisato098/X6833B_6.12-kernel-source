// SPDX-License-Identifier: GPL-2.0-only
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include "tran_fastcharge_algorithm.h"

static int tc30_probe(struct platform_device *pdev)
{
	return tran_fc_algorithm_probe(pdev, TRAN_FC_TC30);
}
static const struct of_device_id tc30_match[] = {
	{ .compatible = "mediatek,charger,tc30" }, { },
};
MODULE_DEVICE_TABLE(of, tc30_match);
static struct platform_driver tc30_driver = {
	.probe = tc30_probe, .remove = tran_fc_algorithm_remove,
	.shutdown = tran_fc_algorithm_shutdown,
	.driver = { .name = "tc30", .of_match_table = tc30_match,
		.pm = pm_sleep_ptr(&tran_fc_algorithm_pm) },
};
module_platform_driver(tc30_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Experimental X6833B TC30 charger algorithm and policy integration");
