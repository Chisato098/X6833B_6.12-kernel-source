// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2019 MediaTek Inc.
 */

/*
 *
 * Filename:
 * ---------
 *    mtk_charger.c
 *
 * Project:
 * --------
 *   Android_Software
 *
 * Description:
 * ------------
 *   This Module defines functions of Battery charging
 *
 * Author:
 * -------
 * Wy Chuang
 *
 */
#include <linux/init.h>		/* For init/exit macros */
#include <linux/module.h>	/* For MODULE_ marcros  */
#include <linux/fs.h>
#include <linux/device.h>
#include <linux/interrupt.h>
#include <linux/spinlock.h>
#include <linux/platform_device.h>
#include <linux/device.h>
#include <linux/kdev_t.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/types.h>
#include <linux/wait.h>
#include <linux/slab.h>
#include <linux/fs.h>
#include <linux/sched.h>
#include <linux/poll.h>
#include <linux/power_supply.h>
#include <linux/pm_wakeup.h>
#include <linux/time.h>
#include <linux/mutex.h>
#include <linux/kthread.h>
#include <linux/proc_fs.h>
#include <linux/platform_device.h>
#include <linux/seq_file.h>
#include <linux/scatterlist.h>
#include <linux/suspend.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/of_address.h>
#include <linux/reboot.h>
#include <linux/mfd/mt6397/core.h>/* PMIC MFD core header */
#include <linux/regmap.h>
#include <linux/of_platform.h>
#include <linux/pm_runtime.h>

#include "mtk_charger.h"
#include "mtk_charger_ovp.h"

int get_uisoc(struct mtk_charger *info)
{
	union power_supply_propval prop = {0};
	struct power_supply *bat_psy = NULL;
	int ret = 0;

	bat_psy = info->bat_manager_psy;

	if (bat_psy == NULL || IS_ERR(bat_psy)) {
		chr_err("%s retry to get bat_psy\n", __func__);
		bat_psy = power_supply_get_by_name("battery");
		info->bat_manager_psy = bat_psy;
	}

	if (bat_psy == NULL || IS_ERR(bat_psy)) {
		chr_err("%s Couldn't get bat_psy\n", __func__);
		ret = 50;
	} else {
		ret = power_supply_get_property(bat_psy,
			POWER_SUPPLY_PROP_CAPACITY, &prop);
		if (ret < 0) {
			chr_err("%s Couldn't get soc\n", __func__);
			ret = 50;
			return ret;
		}
		ret = prop.intval;
	}

	chr_debug("%s:%d\n", __func__,
		ret);
	return ret;
}

int get_chg_output_vbat(struct mtk_charger *info, int *vbat)
{
	int ret = 0;

	ret = charger_dev_get_vbat(info->chg1_dev, vbat);
	if (ret < 0)
		chr_err("%s failed to get vbat from chgIC\n", __func__);
	return ret;
}

int get_battery_voltage(struct mtk_charger *info)
{
	union power_supply_propval prop = {0};
	struct power_supply *bat_psy = NULL;
	int ret = 0;

	bat_psy = info->bat_psy;

	if (bat_psy == NULL || IS_ERR(bat_psy)) {
		chr_err("%s retry to get bat_psy\n", __func__);
		bat_psy = devm_power_supply_get_by_phandle(&info->pdev->dev, "gauge");
		if (IS_ERR_OR_NULL(bat_psy))
			bat_psy = power_supply_get_by_name("battery");
		info->bat_psy = bat_psy;
	}

	if (bat_psy == NULL || IS_ERR(bat_psy)) {
		chr_err("%s Couldn't get bat_psy\n", __func__);
		ret = 3999;
	} else {
		ret = power_supply_get_property(bat_psy,
			POWER_SUPPLY_PROP_VOLTAGE_NOW, &prop);
		if (ret < 0) {
			chr_err("%s Couldn't get vbat\n", __func__);
			ret = 3999;
			return ret;
		}
		ret = prop.intval / 1000;
	}

	chr_debug("%s:%d\n", __func__,
		ret);
	return ret;
}

int get_cs_side_battery_voltage(struct mtk_charger *info, int *vbat)
{
	union power_supply_propval prop = {0};
	struct power_supply *bat_psy = NULL;
	int ret = 0;
	int tmp_ret = 0;

	bat_psy = info->bat2_psy;

	if (bat_psy == NULL || IS_ERR(bat_psy)) {
		chr_debug("%s retry to get bat_psy\n", __func__);
		bat_psy = devm_power_supply_get_by_phandle(&info->pdev->dev, "gauge2");
		info->bat2_psy = bat_psy;
	}

	if (bat_psy == NULL || IS_ERR(bat_psy)) {
		chr_debug("%s Couldn't get bat_psy\n", __func__);
		ret = charger_dev_get_vbat(info->cschg1_dev, vbat);
		if (ret < 0)
			*vbat = 3999;
		else
			ret = FROM_CS_ADC;
	} else {
		tmp_ret = power_supply_get_property(bat_psy,
			POWER_SUPPLY_PROP_VOLTAGE_NOW, &prop);
		if (tmp_ret < 0)
			chr_debug("%s: %d\n", __func__, tmp_ret);
		*vbat = prop.intval / 1000;
		ret = FROM_CHG_IC;
	}

	chr_debug("%s:%d %d\n", __func__,
		ret, *vbat);
	return ret;
}

int get_battery_temperature(struct mtk_charger *info)
{
	union power_supply_propval prop = {0};
	struct power_supply *bat_psy = NULL;
	int ret = 0;
	int tmp_ret = 0;

	bat_psy = info->bat_psy;

	if (bat_psy == NULL || IS_ERR(bat_psy)) {
		chr_err("%s retry to get bat_psy\n", __func__);
		bat_psy = devm_power_supply_get_by_phandle(&info->pdev->dev, "gauge");
		if (IS_ERR_OR_NULL(bat_psy))
			bat_psy = power_supply_get_by_name("battery");
		info->bat_psy = bat_psy;
	}

	if (bat_psy == NULL || IS_ERR(bat_psy)) {
		chr_err("%s Couldn't get bat_psy\n", __func__);
		ret = 27;
	} else {
		tmp_ret = power_supply_get_property(bat_psy,
			POWER_SUPPLY_PROP_TEMP, &prop);
		if (tmp_ret < 0)
			chr_debug("%s: %d\n", __func__, tmp_ret);
		ret = prop.intval / 10;
	}

	chr_debug("%s:%d\n", __func__,
		ret);
	return ret;
}

int get_battery_current(struct mtk_charger *info)
{
	union power_supply_propval prop = {0};
	struct power_supply *bat_psy = NULL;
	int ret = 0;
	int tmp_ret = 0;

	bat_psy = info->bat_psy;

	if (bat_psy == NULL || IS_ERR(bat_psy)) {
		chr_err("%s retry to get bat_psy\n", __func__);
		bat_psy = devm_power_supply_get_by_phandle(&info->pdev->dev, "gauge");
		if (IS_ERR_OR_NULL(bat_psy))
			bat_psy = power_supply_get_by_name("battery");
		info->bat_psy = bat_psy;
	}

	if (bat_psy == NULL || IS_ERR(bat_psy)) {
		chr_err("%s Couldn't get bat_psy\n", __func__);
		ret = 0;
	} else {
		tmp_ret = power_supply_get_property(bat_psy,
			POWER_SUPPLY_PROP_CURRENT_NOW, &prop);
		if (tmp_ret < 0)
			chr_debug("%s: %d\n", __func__, tmp_ret);
		ret = prop.intval / 1000;
	}

	chr_debug("%s:%d\n", __func__,
		ret);
	return ret;
}

int get_cs_side_battery_current(struct mtk_charger *info, int *ibat)
{
	union power_supply_propval prop = {0};
	struct power_supply *bat_psy = NULL;
	int ret = 0;
	int tmp_ret = 0;
	/* return 1: MTK ADC, return 2: SC ADC*/
	bat_psy = info->bat2_psy;

	if (bat_psy == NULL || IS_ERR(bat_psy)) {
		chr_debug("%s retry to get bat_psy\n", __func__);
		bat_psy = devm_power_supply_get_by_phandle(&info->pdev->dev, "gauge2");
		info->bat2_psy = bat_psy;
	}

	if (bat_psy == NULL || IS_ERR(bat_psy)) {
		chr_debug("%s Couldn't get bat_psy\n", __func__);
		ret = charger_cs_get_ibat(info->cschg1_dev, ibat);
		if (ret < 0)
			*ibat = 0;
		else
			ret = FROM_CS_ADC;
	} else {
		tmp_ret = power_supply_get_property(bat_psy,
			POWER_SUPPLY_PROP_CURRENT_NOW, &prop);
		if (tmp_ret < 0)
			chr_debug("%s: %d\n", __func__, tmp_ret);
		*ibat = prop.intval / 1000;
		ret = FROM_CHG_IC;
	}

	chr_debug("%s:%d %d\n", __func__,
		ret, *ibat);
	return ret;
}

static int get_pmic_vbus(struct mtk_charger *info, int *vchr)
{
	union power_supply_propval prop = {0};
	static struct power_supply *chg_psy;
	int ret;

	chg_psy = power_supply_get_by_name("mtk_charger_type");
	if (chg_psy == NULL || IS_ERR(chg_psy)) {
		chr_err("%s Couldn't get chg_psy\n", __func__);
		ret = -1;
	} else {
		ret = power_supply_get_property(chg_psy,
			POWER_SUPPLY_PROP_VOLTAGE_NOW, &prop);
	}
	*vchr = prop.intval;

	chr_debug("%s vbus:%d\n", __func__,
		prop.intval);
	return ret;
}

int get_vbus(struct mtk_charger *info)
{
	int ret = 0;
	int vchr = 0;

	if (info == NULL)
		return 0;
	ret = charger_dev_get_vbus(info->chg1_dev, &vchr);
	if (ret < 0) {
		ret = get_pmic_vbus(info, &vchr);
		if (ret < 0)
			chr_err("%s: get vbus failed: %d\n", __func__, ret);
	} else
		vchr /= 1000;

	return vchr;
}

int get_ibat(struct mtk_charger *info)
{
	int ret = 0;
	int ibat = 0;

	if (info == NULL)
		return -EINVAL;
	ret = charger_dev_get_ibat(info->chg1_dev, &ibat);
	if (ret < 0)
		chr_err("%s: get ibat failed: %d\n", __func__, ret);

	return ibat / 1000;
}

int get_ibus(struct mtk_charger *info)
{
	int ret = 0;
	int ibus = 0;

	if (info == NULL)
		return -EINVAL;
	ret = charger_dev_get_ibus(info->chg1_dev, &ibus);
	if (ret < 0)
		chr_err("%s: get ibus failed: %d\n", __func__, ret);

	return ibus / 1000;
}

bool is_battery_exist(struct mtk_charger *info)
{
	union power_supply_propval prop = {0};
	struct power_supply *bat_psy = NULL;
	int ret = 0;
	int tmp_ret = 0;

	bat_psy = info->bat_psy;

	if (bat_psy == NULL || IS_ERR(bat_psy)) {
		chr_err("%s retry to get bat_psy\n", __func__);
		bat_psy = power_supply_get_by_name("battery");
		info->bat_psy = bat_psy;
	}

	if (bat_psy == NULL || IS_ERR(bat_psy)) {
		chr_err("%s Couldn't get bat_psy\n", __func__);
		ret = 1;
	} else {
		tmp_ret = power_supply_get_property(bat_psy,
			POWER_SUPPLY_PROP_PRESENT, &prop);
		if (tmp_ret < 0)
			chr_debug("%s: %d\n", __func__, tmp_ret);
		ret = prop.intval;
	}

	chr_debug("%s:%d\n", __func__,
		ret);
	return ret;
}

bool is_charger_exist(struct mtk_charger *info)
{
	union power_supply_propval prop = {0};
	static struct power_supply *chg_psy;
	int ret = 0;
	int tmp_ret = 0;

	chg_psy = info->chg_psy;

	if (chg_psy == NULL || IS_ERR(chg_psy)) {
		chr_err("%s retry to get chg_psy\n", __func__);


		chg_psy = power_supply_get_by_name("primary_chg");

		info->chg_psy = chg_psy;
	}

	if (chg_psy == NULL || IS_ERR(chg_psy)) {
		pr_notice("%s Couldn't get chg_psy\n", __func__);
		ret = -1;
	} else {
		tmp_ret = power_supply_get_property(chg_psy,
			POWER_SUPPLY_PROP_ONLINE, &prop);
		if (tmp_ret < 0)
			chr_debug("%s: %d\n", __func__, tmp_ret);
		ret = prop.intval;
	}

	chr_debug("%s:%d\n", __func__,
		ret);
	return ret;
}

int get_charger_type(struct mtk_charger *info)
{
	union power_supply_propval prop = {0};
	union power_supply_propval prop2 = {0};
	union power_supply_propval prop3 = {0};
	static struct power_supply *bc12_psy;
	int ret;

	bc12_psy = info->bc12_psy;

	if (bc12_psy == NULL || IS_ERR(bc12_psy)) {
		chr_err("%s retry to get bc12_psy\n", __func__);

		bc12_psy = power_supply_get_by_name("primary_chg");

		info->bc12_psy = bc12_psy;
	}

	if (bc12_psy == NULL || IS_ERR(bc12_psy)) {
		chr_err("%s Couldn't get bc12_psy\n", __func__);
	} else {
		ret = power_supply_get_property(bc12_psy,
			POWER_SUPPLY_PROP_ONLINE, &prop);
		if (ret < 0)
			chr_debug("%s: %d\n", __func__, ret);
		ret = power_supply_get_property(bc12_psy,
			POWER_SUPPLY_PROP_TYPE, &prop2);
		if (ret < 0)
			chr_debug("%s: %d\n", __func__, ret);
		ret = power_supply_get_property(bc12_psy,
			POWER_SUPPLY_PROP_USB_TYPE, &prop3);
		if (ret < 0)
			chr_debug("%s: %d\n", __func__, ret);

		if (prop.intval == 0 ||
		    (prop2.intval == POWER_SUPPLY_TYPE_USB &&
		    prop3.intval == POWER_SUPPLY_USB_TYPE_UNKNOWN))
			prop2.intval = POWER_SUPPLY_TYPE_UNKNOWN;
	}

	chr_debug("%s online:%d type:%d usb_type:%d\n", __func__,
		prop.intval,
		prop2.intval,
		prop3.intval);

	return prop2.intval;
}

int get_usb_type(struct mtk_charger *info)
{
	union power_supply_propval prop = {0};
	union power_supply_propval prop2 = {0};
	static struct power_supply *bc12_psy;

	int ret = 0;

	bc12_psy = info->bc12_psy;

	if (bc12_psy == NULL || IS_ERR(bc12_psy)) {
		chr_err("%s retry to get bc12_psy\n", __func__);

		bc12_psy = power_supply_get_by_name("primary_chg");

		info->bc12_psy = bc12_psy;
	}
	if (bc12_psy == NULL || IS_ERR(bc12_psy)) {
		chr_err("%s Couldn't get bc12_psy\n", __func__);
	} else {
		ret = power_supply_get_property(bc12_psy,
			POWER_SUPPLY_PROP_ONLINE, &prop);
		if (ret < 0)
			chr_debug("%s Couldn't get cablestat.\n", __func__);
		ret = power_supply_get_property(bc12_psy,
			POWER_SUPPLY_PROP_USB_TYPE, &prop2);
		if (ret < 0)
			chr_debug("%s Couldn't get usbtype.\n", __func__);
	}
	chr_debug("%s online:%d usb_type:%d\n", __func__,
		prop.intval,
		prop2.intval);
	return prop2.intval;
}

int get_charger_temperature(struct mtk_charger *info,
	struct charger_device *chg)
{
	int ret = 0;
	int tchg_min = 0, tchg_max = 0;

	if (info == NULL)
		return 0;

	ret = charger_dev_get_temperature(chg, &tchg_min, &tchg_max);
	if (ret < 0)
		chr_err("%s: get temperature failed: %d\n", __func__, ret);
	else
		ret = (tchg_max + tchg_min) / 2;

	chr_debug("%s:%d\n", __func__,
		ret);
	return ret;
}

int get_charger_charging_current(struct mtk_charger *info,
	struct charger_device *chg)
{
	int ret = 0;
	int olduA = 0;

	if (info == NULL)
		return 0;
	ret = charger_dev_get_charging_current(chg, &olduA);
	if (ret < 0)
		chr_err("%s: get charging current failed: %d\n", __func__, ret);
	else
		ret = olduA;

	chr_debug("%s:%d\n", __func__,
		ret);
	return ret;
}

int get_charger_input_current(struct mtk_charger *info,
	struct charger_device *chg)
{
	int ret = 0;
	int olduA = 0;

	if (info == NULL)
		return 0;
	ret = charger_dev_get_input_current(chg, &olduA);
	if (ret < 0)
		chr_err("%s: get input current failed: %d\n", __func__, ret);
	else
		ret = olduA;

	chr_debug("%s:%d\n", __func__,
		ret);
	return ret;
}

int get_charger_zcv(struct mtk_charger *info,
	struct charger_device *chg)
{
	int ret = 0;
	int zcv = 0;

	if (info == NULL)
		return 0;

	ret = charger_dev_get_zcv(chg, &zcv);
	if (ret < 0)
		chr_err("%s: get charger zcv failed: %d\n", __func__, ret);
	else
		ret = zcv;
	chr_debug("%s:%d\n", __func__,
		ret);
	return ret;
}

static int mtk_ovp_regmap_update(void *data, unsigned int addr,
			       unsigned int mask, unsigned int value)
{
	return regmap_update_bits(data, addr, mask, value);
}

static int mtk_ovp_regmap_read(void *data, unsigned int addr, unsigned int *value)
{
	/* Verify the device, not a possibly successful cache-only update. */
	return regmap_read_bypassed(data, addr, value);
}

unsigned int pmic_get_register_value(struct regmap *map,
	unsigned int addr,
	unsigned int mask,
	unsigned int shift)
{
	unsigned int value = 0;

	regmap_read(map, addr, &value);
	value =
		(value &
		(mask << shift))
		>> shift;
	return value;
}

int disable_hw_ovp(struct mtk_charger *info, int en)
{
	struct device_node *pmic_node;
	struct platform_device *pmic_pdev;
	struct mt6397_chip *chip;
	struct mtk_ovp_io io = { .update = mtk_ovp_regmap_update, .read = mtk_ovp_regmap_read };
	int ret, cleanup;

	if (!info || !info->pdev || (en != 0 && en != 1))
		return -EINVAL;
	pmic_node = of_parse_phandle(info->pdev->dev.of_node, "pmic", 0);
	if (!pmic_node) {
		chr_err("get pmic_node fail\n");
		return -ENODEV;
	}
	/* The old literal field is MT6357-only. The supplied X6833B DT names
	 * MT6366; refuse it until its actual protection owner supplies a checked
	 * implementation, instead of writing unrelated registers successfully.
	 */
	if (!of_device_is_compatible(pmic_node, "mediatek,mt6357")) {
		of_node_put(pmic_node);
		return -EOPNOTSUPP;
	}

	pmic_pdev = of_find_device_by_node(pmic_node);
	of_node_put(pmic_node);
	if (!pmic_pdev) {
		chr_err("get pmic_pdev fail\n");
		return -EPROBE_DEFER;
	}
	/* of_find_device_by_node owns a device reference, not driver data.
	 * Serialize with the PMIC's withdrawal while using its typed regmap.
	 */
	device_lock(&pmic_pdev->dev);
	chip = dev_get_drvdata(&(pmic_pdev->dev));
	if (!pmic_pdev->dev.driver || !chip || !chip->regmap) {
		chr_err("get chip fail\n");
		ret = -ENODEV;
	} else if (chip->chip_id != MT6357_CHIP_ID) {
		ret = -EOPNOTSUPP;
	} else {
		ret = pm_runtime_resume_and_get(&pmic_pdev->dev);
		if (ret < 0)
			goto unlock;
		io.data = chip->regmap;
		ret = mtk_ovp_mt6357_program(&io, en);
		if (ret && !en) {
			/* An uncertain disable must attempt to re-arm protection; even
			 * successful recovery never hides the original error.
			 */
			cleanup = mtk_ovp_mt6357_program(&io, true);
			if (cleanup)
				chr_err("OVP re-arm failed: %d (original %d)\n", cleanup, ret);
		}
		pm_runtime_mark_last_busy(&pmic_pdev->dev);
		cleanup = pm_runtime_put_autosuspend(&pmic_pdev->dev);
		if (!ret && cleanup < 0)
			ret = cleanup;
	}
unlock:
	device_unlock(&pmic_pdev->dev);
	put_device(&pmic_pdev->dev);
	return ret;
}
