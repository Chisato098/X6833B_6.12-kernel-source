// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2021 MediaTek Inc.
 */

#include <linux/fs.h>
#include <linux/module.h>
#include <linux/of_device.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>

#include <mtk_cpupm_dbg.h>
#include <lpm_dbg_common_v1.h>
#include <lpm_module.h>

#include <lpm_dbg_fs_common.h>
#include <lpm_dbg_logger.h>

#include "lpm_trace_event.h"
#include <dbg_fs.h>
#include <dbg_power_gs.h>
#include <lpm_logger.h>

static int __init dbg_early_initcall(void)
{
	return 0;
}
#ifndef MTK_LPM_MODE_MODULE
subsys_initcall(dbg_early_initcall);
#endif

static int __init dbg_device_initcall(void)
{
	dbg_ops_register();
	lpm_dbg_common_fs_init();
	dbg_fs_init();
	mtk_cpupm_dbg_init();
#if IS_ENABLED(CONFIG_MTK_LPM_GS_DUMP_SUPPORT)
	power_gs_init();
#endif
	return 0;
}

static int __init dbg_late_initcall(void)
{
	lpm_trace_init();
	lpm_logger_init();
	return 0;
}
#ifndef MTK_LPM_MODE_MODULE
late_initcall_sync(dbg_late_initcall);
#endif

static bool __init lpm_has_window(const char *compatible, size_t size)
{
	struct of_phandle_args irq;
	struct device_node *node;
	struct resource res;
	bool ready;

	node = of_find_compatible_node(NULL, NULL, compatible);
	ready = node && of_device_is_available(node) &&
		!of_address_to_resource(node, 0, &res) && resource_size(&res) >= size;
	if (ready && !strcmp(compatible, "mediatek,sleep")) {
		ready = !of_irq_parse_one(node, 0, &irq);
		if (ready)
			of_node_put(irq.np);
	}
	of_node_put(node);
	return ready;
}

int __init dbg_init(void)
{
	int ret;

	/* dbg_fs_init() issues a firmware call before the logger maps SPM. */
	if (!lpm_has_window("mediatek,sleep", 0xa00) ||
	    !lpm_has_window("mediatek,mcusys-ctrl", 0x1000) ||
	    !lpm_has_window("mediatek,cpupm-sysram", 0x500)) {
		pr_notice("LPM: MT6789 debug resources unavailable\n");
		return -ENODEV;
	}
#ifdef MTK_LPM_MODE_MODULE
	ret = dbg_early_initcall();
	if (ret)
		return ret;
#endif
	ret = lpm_dbg_pm_init();
	if (ret)
		return ret;

	dbg_device_initcall();
#ifdef MTK_LPM_MODE_MODULE
	dbg_late_initcall();
#endif
	return 0;
}

/* The common logger retains callbacks in syscore ops and the LPM notifier. */
module_init(dbg_init);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("mt6789 low power debug module");
MODULE_AUTHOR("MediaTek Inc.");
