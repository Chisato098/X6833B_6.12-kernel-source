// SPDX-License-Identifier: GPL-2.0-only
/* QEMU only. Run the MediaTek algorithm against the board tables in memory. */
#include <linux/module.h>
#include <linux/netlink.h>
#include <linux/power_supply.h>

#include "gauge_probe.h"

static struct mtk_battery_manager manager;
static struct mtk_battery battery;
static struct mtk_gauge gauge;
static struct platform_device device;
static struct mtk_gauge_sysfs_field_info fields[GAUGE_PROP_MAX];
static struct afw_data_param request, reply;
static int adc, bias, rtc, present, writes, resets;

void disable_all_irq(struct mtk_battery *gm)
{
	pr_err("gauge-test: unexpected IRQ request\n");
}

static int sample_get(struct mtk_gauge *g, struct mtk_gauge_sysfs_field_info *a, int *v)
{
	switch (a->prop) {
	case GAUGE_PROP_BATTERY_EXIST:
		*v = present;
		break;
	case GAUGE_PROP_RTC_UI_SOC:
		*v = rtc;
		break;
	case GAUGE_PROP_CON0_SOC:
		*v = rtc ? rtc - 3 : 0;
		break;
	case GAUGE_PROP_PTIM_BATTERY_VOLTAGE:
	case GAUGE_PROP_BATTERY_VOLTAGE:
		*v = 3910;
		break;
	case GAUGE_PROP_BATTERY_TEMPERATURE_ADC:
		*v = adc;
		break;
	case GAUGE_PROP_BIF_VOLTAGE:
		*v = bias;
		break;
	case GAUGE_PROP_BATTERY_CURRENT:
		*v = -2654;
		break;
	default:
		*v = 0;
	}
	return 0;
}

static int sample_set(struct mtk_gauge *g, struct mtk_gauge_sysfs_field_info *a, int v)
{
	writes++;
	return 0;
}

int probe_battery_set(struct mtk_battery *gm, enum battery_property bp, int val)
{
	if (bp == BAT_PROP_INIT_DONE)
		gm->init_flag = val;
	else if (bp == BAT_PROP_UISOC)
		gm->ui_soc = (val + 50) / 100;
	else if (bp == BAT_PROP_FG_RESET)
		resets++;
	return 0;
}

static int run_case(int saved, int exists)
{
	struct mtk_battery *gm = &battery;
	const struct VersionControl v753 = { 19, 118, 17, 776, 39020 };
	int i, before;

	memset(gm, 0, sizeof(*gm));
	memset(&manager, 0, sizeof(manager));
	manager.gm_no = 1;
	manager.gm1 = gm;
	gm->gauge = &gauge;
	gauge.gm = gm;
	gauge.pdev = &device;
	gauge.name = "gauge-test";
	gauge.attr = fields;
	gm->fixed_bat_tmp = 0xffff;
	gm->tmp_table = fg_temp_table;
	fg_prop_control_init(gm);
	fg_custom_init_from_header(gm);
	fg_custom_init_from_dts(&device, gm);
	gm->is_probe_done = true;
	for (i = 1; i <= 9; i++) {
		gm->bootmode = i;
		if (x6833b_kernel_gauge(gm))
			return -EINVAL;
	}
	gm->bootmode = 0;
	gm->disableGM30 = true;
	if (x6833b_kernel_gauge(gm))
		return -EINVAL;
	gm->disableGM30 = false;
	if (!x6833b_kernel_gauge(gm) || x6833b_replay_soc(&manager))
		return -EINVAL;
	gm->algo.active = true;
	adc = 573;
	bias = 2800;
	rtc = saved;
	present = exists;
	writes = 0;
	resets = 0;
	battery_algo_init(gm);
	pr_info("gauge-test: present=%d rtc=%d ui=%d temp=%d resets=%d writes=%d\n",
		exists, saved, gm->ui_soc, gm->tbat_precise, resets, writes);
	if (!exists)
		return writes || resets || x6833b_replay_soc(&manager) ? -EINVAL : 0;
	if (!x6833b_replay_soc(&manager) || !writes || resets != 1 ||
	    (saved && gm->ui_soc != saved) || gm->ui_soc <= 0 || gm->ui_soc > 100 ||
	    gm->tbat_precise < 300 || gm->tbat_precise > 450)
		return -EINVAL;
	manager.gm_no = 2;
	if (x6833b_replay_soc(&manager))
		return -EINVAL;
	manager.gm_no = 1;
	gm->bat_plug_out = true;
	if (x6833b_replay_soc(&manager))
		return -EINVAL;
	gm->bat_plug_out = false;
	before = writes;
	request.total_size = sizeof(v753);
	request.size = sizeof(v753);
	memcpy(request.input, &v753, sizeof(v753));
	for (i = 0; i < 2; i++)
		fg_daemon_send_data(gm, FG_DAEMON_CMD_SEND_VERSION_CONTROL,
				    (char *)&request, (char *)&reply, 0);
	if (writes != before || resets != 1 || reply.size != sizeof(v753))
		return -EINVAL;
	return 0;
}

static int __init gauge_test_init(void)
{
	int i, ret;

	if (!of_device_is_compatible(of_root, "linux,dummy-virt"))
		return -ENODEV;
	device.dev.of_node = of_find_node_by_path("/gauge-test");
	if (!device.dev.of_node)
		return -ENODEV;
	mutex_init(&gauge.ops_lock);
	for (i = 0; i < ARRAY_SIZE(fields); i++) {
		fields[i].prop = i;
		fields[i].get = sample_get;
		fields[i].set = sample_set;
	}
	pr_info("gauge-test: ABI %d %d %zu %zu\n", FG_DAEMON_CMD_FROM_USER_NUMBER,
		FG_KERNEL_CMD_FROM_USER_NUMBER, sizeof(struct fuel_gauge_custom_data),
		sizeof(struct fuel_gauge_table_custom_data));
	ret = run_case(61, 1) ?: run_case(34, 1) ?: run_case(0, 1) ?: run_case(0, 0);
	of_node_put(device.dev.of_node);
	return ret;
}
module_init(gauge_test_init);
MODULE_LICENSE("GPL");
