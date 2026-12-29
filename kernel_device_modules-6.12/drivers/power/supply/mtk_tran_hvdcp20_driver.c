// SPDX-License-Identifier: GPL-2.0-only
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include "tran_fastcharge_algorithm.h"

static int hvdcp20_probe(struct platform_device *pdev)
{
	return tran_fc_algorithm_probe(pdev, TRAN_FC_HVDCP20);
}
static const struct of_device_id hvdcp20_match[] = {
	{ .compatible = "mediatek,charger,hvdcp20" }, { },
};
MODULE_DEVICE_TABLE(of, hvdcp20_match);
static struct platform_driver hvdcp20_driver = {
	.probe = hvdcp20_probe, .remove = tran_fc_algorithm_remove,
	.shutdown = tran_fc_algorithm_shutdown,
	.driver = { .name = "hvdcp20", .of_match_table = hvdcp20_match,
		.pm = pm_sleep_ptr(&tran_fc_algorithm_pm) },
};
module_platform_driver(hvdcp20_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Experimental X6833B HVDCP20 charger algorithm and policy integration");
