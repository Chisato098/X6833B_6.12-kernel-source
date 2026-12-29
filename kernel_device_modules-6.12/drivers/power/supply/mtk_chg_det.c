// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2019 MediaTek Inc.
 * Author Wy Chuang<wy.chuang@mediatek.com>
 */

#include <linux/device.h>
#include <linux/iio/consumer.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/power_supply.h>
#include <linux/reboot.h>
#include <linux/suspend.h>

#define PMIC_RGS_CHRDET_ADDR		(0xa88)
#define PMIC_RGS_CHRDET_MASK		(0x1)
#define PMIC_RGS_CHRDET_SHIFT	(5)

#define R_CHARGER_1	330
#define R_CHARGER_2	39

struct mtk_chr_det {
	struct regmap *regmap;
	struct platform_device *pdev;

	struct power_supply *bc12_psy;
	struct power_supply_desc psy_desc;
	struct power_supply_config psy_cfg;
	struct power_supply *psy;
	struct iio_channel *chan_vbus;
	//BSP:modify LGQNHBJE-406 by jie.hu 20220526 start
	struct notifier_block type_nb;
	struct work_struct chr_work;
	struct work_struct rechr_work;
	int det_cnt;
	//BSP:modify LGQNHBJE-406 by jie.hu 20220526 end

	enum power_supply_usb_type type;

	/* suspend notify */
	struct notifier_block pm_nb;
	bool is_suspend;

	u32 bootmode;
	u32 boottype;
	bool vcdt_int_active;
	bool stopping;
	bool pm_registered;
	bool psy_registered;
	int irq;
};

struct tag_bootmode {
	u32 size;
	u32 tag;
	u32 bootmode;
	u32 boottype;
};

static enum power_supply_property chr_type_properties[] = {
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
};

static int read_chrdet(struct mtk_chr_det *info, unsigned int *value)
{
	unsigned int reg;
	int ret = regmap_read(info->regmap, PMIC_RGS_CHRDET_ADDR, &reg);

	/* A failed PMIC read must not masquerade as an unplug event. */
	if (ret)
		return ret;
	*value = (reg >> PMIC_RGS_CHRDET_SHIFT) & PMIC_RGS_CHRDET_MASK;
	return 0;
}

static int get_vbus_voltage(struct mtk_chr_det *info,
	int *val)
{
	int ret;

	if (!IS_ERR(info->chan_vbus)) {
		ret = iio_read_channel_processed(info->chan_vbus, val);
		if (ret < 0)
			return ret;
	} else {
		//pr_notice("[%s]chan error\n", __func__);
		ret = -ENOTSUPP;
	}

	if (ret < 0)
		return ret;
	if (*val < 0 || *val > INT_MAX / (R_CHARGER_1 + R_CHARGER_2))
		return -ERANGE;
	*val = *val * (R_CHARGER_1 + R_CHARGER_2) / R_CHARGER_2;

	return 0;
}


static void do_charger_detect(struct mtk_chr_det *info, bool en)
{
	union power_supply_propval prop_online;
	int ret = 0;

	if (READ_ONCE(info->stopping))
		return;
	prop_online.intval = en;

	ret = power_supply_set_property(info->bc12_psy,
			POWER_SUPPLY_PROP_ONLINE, &prop_online);
	if (ret)
		pr_info("%s: Failed to set online property\n", __func__);
}

static int mtk_chr_det_pm_event(struct notifier_block *notifier,
			unsigned long pm_event, void *unused)
{
	struct mtk_chr_det *info;

	info = (struct mtk_chr_det *)container_of(notifier,
		struct mtk_chr_det, pm_nb);

	switch (pm_event) {
	case PM_SUSPEND_PREPARE:
		WRITE_ONCE(info->is_suspend, true);
		pr_info("%s: enter PM_SUSPEND_PREPARE\n", __func__);
		break;
	case PM_POST_SUSPEND:
		WRITE_ONCE(info->is_suspend, false);
		pr_info("%s: enter PM_POST_SUSPEND\n", __func__);
		break;
	default:
		break;
	}
	return NOTIFY_DONE;
}

//BSP:modify LGQNHBJE-406 by jie.hu 20220526 start
static void get_charger_type(struct mtk_chr_det *info, bool en)
{
	union power_supply_propval prop_type, prop_usb_type;
	int ret = 0;

	ret = power_supply_get_property(info->bc12_psy,
			POWER_SUPPLY_PROP_TYPE, &prop_type);
	if (ret)
		return;
	ret = power_supply_get_property(info->bc12_psy,
			POWER_SUPPLY_PROP_USB_TYPE, &prop_usb_type);
	if (ret)
		return;
	pr_notice("type:%d usb_type:%d ret:%d\n", prop_type.intval, prop_usb_type.intval, ret);
	if ((prop_type.intval == POWER_SUPPLY_TYPE_USB) &&
			(prop_usb_type.intval == POWER_SUPPLY_USB_TYPE_DCP) && info->det_cnt < 10) {
		pr_notice("%s: det_cnt:%d\n", __func__, info->det_cnt);
		info->det_cnt++;
		do_charger_detect(info, en);
	}
}
//BSP:modify LGQNHBJE-406 by jie.hu 20220526 end
#if IS_ENABLED(CONFIG_TRAN_FOLD_DISPLAY)
extern int mtkfb_set_backlight_level(unsigned int level);
#endif
static void do_charger_detection_work(struct work_struct *dwork)
{
//BSP:modify LGQNHBJE-406 by jie.hu 20220526 start
//	struct work_struct *dwork = to_delayed_work(data);
	struct mtk_chr_det *info = (struct mtk_chr_det *)container_of(
					dwork, struct mtk_chr_det, chr_work);
//BSP:modify LGQNHBJE-406 by jie.hu 20220526 end
	unsigned int chrdet = 0;

	if (READ_ONCE(info->stopping) || read_chrdet(info, &chrdet))
		return;

	pr_notice("%s: chrdet:%d\n", __func__, chrdet);
	if (chrdet) {
		do_charger_detect(info, chrdet);
	} else {
		/* 8 = KERNEL_POWER_OFF_CHARGING_BOOT */
		/* 9 = LOW_POWER_OFF_CHARGING_BOOT */
		if (info->bootmode == 8 || info->bootmode == 9) {
			pr_info("%s: Unplug Charger/USB\n", __func__);

			while (!READ_ONCE(info->stopping)) {
				if (!READ_ONCE(info->is_suspend)) {
					pr_info("%s, not in suspend, shutdown\n", __func__);
					#if IS_ENABLED(CONFIG_TRAN_FOLD_DISPLAY)
					mtkfb_set_backlight_level(0);
					#endif
					kernel_power_off();
					return;
				} else {
					pr_info("%s, suspend, cannot shutdown\n", __func__);
					msleep(20);
				}
			}
		}
	}
}

//BSP:modify LGQNHBJE-406 by jie.hu 20220819 start
static void redetect_charger_detection_work(struct work_struct *dwork)
{
	struct mtk_chr_det *info = (struct mtk_chr_det *)container_of(
					dwork, struct mtk_chr_det, rechr_work);
	unsigned int chrdet = 0;

	if (READ_ONCE(info->stopping))
		return;
	if (read_chrdet(info, &chrdet))
		return;
	if (!chrdet) {
		info->det_cnt = 0;
		return;
	}
	get_charger_type(info, chrdet);
}
//BSP:modify LGQNHBJE-406 by jie.hu 20220819 end

static irqreturn_t chrdet_int_handler(int irq, void *data)
{
	struct mtk_chr_det *info = data;
	unsigned int chrdet = 0;

	if (READ_ONCE(info->stopping) || read_chrdet(info, &chrdet))
		return IRQ_HANDLED;
	pr_notice("%s: chrdet:%d\n", __func__, chrdet);
	do_charger_detect(info, chrdet);

	//BSP:modify USICPRO-22079 by lin.xiang 20230412 start
	if (info->bootmode == 8 || info->bootmode == 9)
		schedule_work(&info->chr_work);
	//BSP:modify USICPRO-22079 by lin.xiang 20230412 end

	return IRQ_HANDLED;
}

static int psy_chr_type_get_property(struct power_supply *psy,
	enum power_supply_property psp, union power_supply_propval *val)
{
	struct mtk_chr_det *info;
	int vbus = 0, ret;

	pr_notice("%s: prop:%d\n", __func__, psp);
	info = (struct mtk_chr_det *)power_supply_get_drvdata(psy);

	switch (psp) {
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = get_vbus_voltage(info, &vbus);

		if (ret)
			return ret;
		val->intval = vbus;
		break;
	default:
		return -EINVAL;
	}

	return 0;
}

static int check_boot_mode(struct mtk_chr_det *info, struct device *dev)
{
	struct device_node *boot_node = NULL;
	struct tag_bootmode *tag = NULL;
	int len;

	boot_node = of_parse_phandle(dev->of_node, "bootmode", 0);
	if (!boot_node)
		pr_notice("%s: failed to get boot mode phandle\n", __func__);
	else {
		tag = (struct tag_bootmode *)of_get_property(boot_node,
							"atag,boot", &len);
		if (!tag || len < sizeof(*tag))
			pr_notice("%s: failed to get atag,boot\n", __func__);
		else {
			pr_notice("%s: size:0x%x tag:0x%x bootmode:0x%x boottype:0x%x\n",
				__func__, tag->size, tag->tag,
				tag->bootmode, tag->boottype);
			info->bootmode = tag->bootmode;
			info->boottype = tag->boottype;
		}
		of_node_put(boot_node);
	}
	return 0;
}

//BSP:modify LGQNHBJE-406 by jie.hu 20220819 start
static int chg_type_try_psy_notifier_cb(struct notifier_block *nb,
			unsigned long event, void *data)
{
	struct power_supply *psy = data;
	struct power_supply *chg_type_psy;
	struct mtk_chr_det *mci = (struct mtk_chr_det *)container_of(nb,
						    struct mtk_chr_det, type_nb);

	if (READ_ONCE(mci->stopping) || event != PSY_EVENT_PROP_CHANGED){
		pr_info("%s no CHANGED\n",__func__);
		return NOTIFY_OK;
	}

	chg_type_psy = mci->bc12_psy;

	if (IS_ERR_OR_NULL(chg_type_psy)) {
		return NOTIFY_OK;
	}

	if (psy == chg_type_psy) {
		pr_info("%s: rechg_work\n", __func__);
		schedule_work(&mci->rechr_work);
	}

	return NOTIFY_OK;
}
//BSP:modify LGQNHBJE-406 by jie.hu 20220819 end

static void release_bc12(void *data)
{
	power_supply_put(data);
}

static void stop_chr_det(void *data)
{
	struct mtk_chr_det *info = data;

	WRITE_ONCE(info->stopping, true);
	if (info->irq >= 0) {
		devm_free_irq(&info->pdev->dev, info->irq, info);
		info->irq = -1;
	}
	if (info->psy_registered) {
		power_supply_unreg_notifier(&info->type_nb);
		info->psy_registered = false;
	}
	if (info->pm_registered) {
		unregister_pm_notifier(&info->pm_nb);
		info->pm_registered = false;
	}
	cancel_work_sync(&info->chr_work);
	cancel_work_sync(&info->rechr_work);
}

static int mtk_chr_det_probe(struct platform_device *pdev)
{
	struct mtk_chr_det *info;
	struct iio_channel *chan_vbus;
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	int ret = 0;

	pr_notice("%s: starts\n", __func__);

	chan_vbus = devm_iio_channel_get(
		&pdev->dev, "pmic_vbus");
	if (IS_ERR(chan_vbus)) {
		return dev_err_probe(dev, PTR_ERR(chan_vbus), "pmic_vbus unavailable\n");
	}

	info = devm_kzalloc(&pdev->dev, sizeof(*info),
		GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	if (!dev->parent)
		return -ENODEV;
	info->regmap = dev_get_regmap(dev->parent, NULL);
	if (!info->regmap)
		return dev_err_probe(dev, -ENODEV, "parent PMIC regmap unavailable\n");

	dev_set_drvdata(&pdev->dev, info);
	info->pdev = pdev;
	info->chan_vbus = chan_vbus;
	info->irq = -1;
	INIT_WORK(&info->chr_work, do_charger_detection_work);
	INIT_WORK(&info->rechr_work, redetect_charger_detection_work);

	check_boot_mode(info, &pdev->dev);

	info->bc12_psy = devm_power_supply_get_by_phandle(&pdev->dev, "bc12");
	if (IS_ERR_OR_NULL(info->bc12_psy)) {
		if (of_find_property(np, "bc12", NULL))
			return dev_err_probe(dev, info->bc12_psy ? PTR_ERR(info->bc12_psy) :
					     -EPROBE_DEFER, "bc12 supply unavailable\n");
		info->bc12_psy = power_supply_get_by_name("charger");
		if (!info->bc12_psy)
			return -EPROBE_DEFER;
		ret = devm_add_action_or_reset(dev, release_bc12, info->bc12_psy);
		if (ret)
			return ret;
	}

	info->psy_desc.name = "mtk_charger_type";
	info->psy_desc.type = POWER_SUPPLY_TYPE_UNKNOWN;
	info->psy_desc.properties = chr_type_properties;
	info->psy_desc.num_properties = ARRAY_SIZE(chr_type_properties);
	info->psy_desc.get_property = psy_chr_type_get_property;
	info->psy_cfg.drv_data = info;
	info->psy_cfg.of_node = np;

	info->psy = devm_power_supply_register(dev, &info->psy_desc, &info->psy_cfg);
	if (IS_ERR(info->psy))
		return PTR_ERR(info->psy);

	info->pm_nb.notifier_call = mtk_chr_det_pm_event;
	//BSP:add for pm notify register by lei.shi5 20221206 start
	ret = register_pm_notifier(&info->pm_nb);
	if (ret)
		return ret;
	info->pm_registered = true;
	//BSP:add for pm notify register by lei.shi5 20221206 end

	if (device_property_read_bool(dev, "vcdt_int_active"))
		info->vcdt_int_active = true;

	pr_notice("%s: vcdt_int_active:%d\n", __func__, info->vcdt_int_active);

	//BSP:modify LGQNHBJE-406 by jie.hu 20220819 start
	//BSP:modify LGQNHBJE-406 by jie.hu 20220819 end
	if (info->vcdt_int_active) {
		//BSP:modify LGQNHBJE-406 by jie.hu 20220526 start
		info->type_nb.notifier_call = chg_type_try_psy_notifier_cb;
		ret = power_supply_reg_notifier(&info->type_nb);
		if (ret)
			goto stop;
		info->psy_registered = true;
		//BSP:modify LGQNHBJE-406 by jie.hu 20220526 end
		ret = platform_get_irq_byname(pdev, "CHRDET");
		if (ret < 0)
			goto stop;
		info->irq = ret;
		ret = devm_request_threaded_irq(&pdev->dev,
			info->irq, NULL,
			chrdet_int_handler, IRQF_TRIGGER_HIGH | IRQF_ONESHOT, "CHRDET", info);
		if (ret < 0) {
			info->irq = -1;
			goto stop;
		}
	}
	ret = devm_add_action_or_reset(dev, stop_chr_det, info);
	if (ret)
		return ret;
	if (info->vcdt_int_active)
		schedule_work(&info->chr_work);

	pr_notice("%s: done\n", __func__);

	return 0;
stop:
	stop_chr_det(info);
	return ret;
}

static const struct of_device_id mtk_chr_det_of_match[] = {
	{.compatible = "mediatek,mtk-chr-det",},
	{},
};

MODULE_DEVICE_TABLE(of, mtk_chr_det_of_match);

static struct platform_driver mtk_chr_det_driver = {
	.probe = mtk_chr_det_probe,
	.driver = {
		.name = "mtk-charger-detection",
		.of_match_table = mtk_chr_det_of_match,
		},
};

static int __init mtk_chr_det_init(void)
{
	return platform_driver_register(&mtk_chr_det_driver);
}
module_init(mtk_chr_det_init);

static void __exit mtk_chr_det_exit(void)
{
	platform_driver_unregister(&mtk_chr_det_driver);
}
module_exit(mtk_chr_det_exit);

MODULE_AUTHOR("gerard.huangn <gerard.huang@mediatek.com>");
MODULE_DESCRIPTION("MTK Charger Type Detection Driver");
MODULE_LICENSE("GPL");
