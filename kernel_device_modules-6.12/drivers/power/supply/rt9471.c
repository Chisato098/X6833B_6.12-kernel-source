// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2023 Transsion Inc.
 * X6833B primary switching charger. Register sequences and charger operations
 * adapted from GPL tc_rt9471.c 1.0.17_MTK, hoshiyomiX/android_kernel_infinix_gt30pro
 * at c14e96b75da48409c33eaab843a9d79a34325e96, blob 3a4db5bed2b2c7d42c9e38f8345918cd3d266239.
 * The board limits, interrupt set and additional callbacks follow X6833B V908.
 */
#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/linear_range.h>
#include <linux/module.h>
#include <linux/of_gpio.h>
#include <linux/phy/phy.h>
#include <linux/power_supply.h>
#include <linux/reboot.h>
#include <linux/regulator/driver.h>

#include "charger_transsion.h"
#include "mtk_chg_type_det.h"
#include "rt9471_regs.h"

#define RT9471_CV_LIMIT		4450000
#define RT9471_VBUS_OVP		14000000
#define RT9471_PHY_BC11_SET	1
#define RT9471_PHY_BC11_CLR	2
#define RT9471_IRQ_BYTES	4

enum rt9471_irq {
	IRQ_BC12_DONE = 0,
	IRQ_RECHG = 2,
	IRQ_CHG_DONE = 3,
	IRQ_CHG_RDY = 6,
	IRQ_BATOV = 9,
	IRQ_TIMEOUT = 11,
	IRQ_MIVR = 15,
	IRQ_AICC = 18,
	IRQ_PE = 19,
	IRQ_OTG_FAULT = 24,
	IRQ_WDT = 29,
	IRQ_VAC_OV = 30,
};

static const char * const rt9471_irqs[RT9471_IRQ_BYTES * 8] = {
	[IRQ_BC12_DONE] = "bc12_done",
	[IRQ_RECHG] = "rechg",
	[IRQ_CHG_DONE] = "chg_done",
	[IRQ_CHG_RDY] = "chg_rdy",
	[IRQ_BATOV] = "chg_batov",
	[IRQ_TIMEOUT] = "chg_tout",
	[IRQ_MIVR] = "chg_mivr",
	[IRQ_AICC] = "aicc_done",
	[IRQ_PE] = "pe_done",
	[IRQ_OTG_FAULT] = "otg_fault",
	[IRQ_WDT] = "wdt",
	[IRQ_VAC_OV] = "vac_ov",
};

static const struct linear_range rt9471_ranges[F_MAX_FIELDS] = {
	[F_VMIVR] = LINEAR_RANGE(RT9471_MIVR_MIN, 0, 15, RT9471_MIVR_STEP),
	[F_IAICR] = LINEAR_RANGE(RT9471_AICR_MIN, 1, 63, RT9471_AICR_STEP),
	[F_CV] = LINEAR_RANGE(RT9471_CV_MIN, 0, 55, RT9471_CV_STEP),
	[F_CC] = LINEAR_RANGE(RT9471_ICHG_MIN, 0, 63, RT9471_ICHG_STEP),
	[F_IEOC] = LINEAR_RANGE(RT9471_IEOC_MIN, 0, 15, RT9471_IEOC_STEP),
	[F_CHG_TMR] = LINEAR_RANGE(RT9471_SAFETMR_MIN, 0, 3, RT9471_SAFETMR_STEP),
	[F_PE20_CODE] = LINEAR_RANGE(RT9471_PE20_CODE_MIN, 0, 29, RT9471_PE20_CODE_STEP),
	[F_OTG_CV] = LINEAR_RANGE(4850000, 0, 3, 150000),
};

/* Validate the active board description before touching any control register. */
static const struct {
	const char *name;
	u32 value;
} rt9471_required[] = {
	{ "vac_ovp", RT9471_VBUS_OVP }, { "mivr", 4400000 }, { "aicr", 500000 },
	{ "cv", RT9471_CV_LIMIT }, { "ichg", 1500000 }, { "ieoc", 350000 },
	{ "safe_tmr", 10 }, { "wdt", 40 }, { "mivr_track", 0 }, { "bc12_sel", 0 },
};

struct rt9471_chip {
	struct device *dev;
	struct i2c_client *client;
	struct regmap *map;
	struct regmap_field *field[F_MAX_FIELDS];
	struct phy *usb_phy;
	struct gpio_desc *dp;
	struct gpio_desc *dm;
	struct charger_device *chg;
	struct power_supply *psy[2];
	struct power_supply_desc desc[2];
	char *consumers[3];
	struct regulator_dev *vbus;
	struct delayed_work bc12_work;
	struct delayed_work buck_work;
	struct completion done;
	/* Serializes hardware changes, including the paired hidden-mode writes. */
	struct mutex lock;
	u8 mask[RT9471_IRQ_BYTES];
	unsigned int revision;
	unsigned int generation;
	unsigned int retries;
	unsigned int bc12_checks;
	bool recovery_usb;
	unsigned int pending;
	int irq;
	enum power_supply_usb_type usb_type;
	bool online;
	bool ready;
	bool otg;
	bool blocked;
	bool force_hz;
	bool path_disabled;
	bool phy_charging;
	bool dm_manual;
	bool ffc_done;
	bool faulted;
	bool buck_once;
	bool shipping;
	bool irq_wake;
	bool irq_active;
	bool stopping;
};

static int field_set(struct rt9471_chip *chip, enum rt9471_fields id, unsigned int val)
{
	return regmap_field_write(chip->field[id], val);
}

static int field_get(struct rt9471_chip *chip, enum rt9471_fields id, unsigned int *val)
{
	return regmap_field_read(chip->field[id], val);
}

static int rt9471_write_value(struct rt9471_chip *chip, enum rt9471_fields id, u32 val)
{
	const struct linear_range *r = &rt9471_ranges[id];
	unsigned int sel;

	if (chip->recovery_usb) {
		if (id == F_CC || id == F_IAICR)
			val = min(val, 500000U);
		if (id == F_CV)
			val = min(val, 4200000U);
	}
	if (!r->step || val < r->min)
		return -ERANGE;
	/* The last AICR code is 3.2 A. Do not round a smaller request up. */
	if (id == F_IAICR && val >= 3100000 && val <= RT9471_AICR_MAX)
		return field_set(chip, id, r->max_sel - (val < RT9471_AICR_MAX));
	if (val > r->min + r->step * (r->max_sel - r->min_sel))
		return -ERANGE;
	linear_range_get_selector_within(r, val, &sel);
	return field_set(chip, id, sel);
}

static int rt9471_read_value(struct rt9471_chip *chip, enum rt9471_fields id, u32 *val)
{
	const struct linear_range *r = &rt9471_ranges[id];
	unsigned int sel;
	int ret = field_get(chip, id, &sel);

	if (ret)
		return ret;
	if (id == F_IAICR && sel == r->max_sel) {
		*val = RT9471_AICR_MAX;
		return 0;
	}
	return linear_range_get_value(r, sel, val);
}

static int rt9471_hidden_begin(struct rt9471_chip *chip)
{
	static const u8 key[] = { 0x69, 0x96 };
	int ret;

	lockdep_assert_held(&chip->lock);
	ret = regmap_bulk_write(chip->map, RT9471_REG_PASSCODE1, key, sizeof(key));
	if (ret)
		regmap_write(chip->map, RT9471_REG_PASSCODE1, 0);
	return ret;
}

static int rt9471_hidden_end(struct rt9471_chip *chip, int err)
{
	int ret = regmap_write(chip->map, RT9471_REG_PASSCODE1, 0);

	if (ret) {
		regmap_write(chip->map, RT9471_REG_PASSCODE1, 0);
		dev_err(chip->dev, "cannot close register window: %d\n", ret);
	}
	return err ?: ret;
}

static int rt9471_set_sink(struct rt9471_chip *chip, bool en)
{
	int ret = rt9471_hidden_begin(chip);

	if (ret)
		return ret;
	ret = field_set(chip, F_FORCE_EN_VBUS_SINK, en);
	return rt9471_hidden_end(chip, ret);
}

static int rt9471_set_dm_0_6_v(struct rt9471_chip *chip, bool en)
{
	int ret = rt9471_hidden_begin(chip);
	int err;

	if (ret)
		return ret;
	ret = regmap_write(chip->map, RT9471_REG_MANUAL_MODE, 1);
	if (!ret)
		ret = regmap_write(chip->map, RT9471_REG_DM_0_6_V, en ? 0x60 : 0);
	if (!en || ret) {
		err = regmap_write(chip->map, RT9471_REG_MANUAL_MODE, 0);
		ret = ret ?: err;
	}
	chip->dm_manual = en || ret;
	return rt9471_hidden_end(chip, ret);
}

static int rt9471_lines(struct rt9471_chip *chip, bool dp, bool dm)
{
	int ret, err;

	ret = gpiod_direction_output_raw(chip->dp, dp);
	err = gpiod_direction_output_raw(chip->dm, dm && !ret);
	if ((ret || err) && (dp || dm)) {
		gpiod_direction_output_raw(chip->dp, 0);
		gpiod_direction_output_raw(chip->dm, 0);
	}
	return ret ?: err;
}

static int rt9471_restore_lines(struct rt9471_chip *chip)
{
	int ret = rt9471_lines(chip, false, false);
	int err = field_set(chip, F_DP0P6, 0);

	ret = ret ?: err;
	if (chip->dm_manual) {
		err = rt9471_set_dm_0_6_v(chip, false);
		ret = ret ?: err;
	}
	return ret;
}

static int rt9471_phy(struct rt9471_chip *chip, bool charge)
{
	int ret;

	if (chip->phy_charging == charge)
		return 0;
	ret = phy_set_mode_ext(chip->usb_phy, PHY_MODE_USB_DEVICE,
			       charge ? RT9471_PHY_BC11_SET : RT9471_PHY_BC11_CLR);
	if (!ret)
		chip->phy_charging = charge;
	return ret;
}

static int rt9471_bc12(struct rt9471_chip *chip, bool en)
{
	/* Keep the two writes in a single I2C transaction, as on the OEM BSP. */
	u8 off[] = { RT9471_REG_DPDMDET, 0 };
	u8 on[] = { RT9471_REG_DPDMDET, 0 };
	struct i2c_msg msgs[] = {
		{ .addr = chip->client->addr, .len = sizeof(off), .buf = off },
		{ .addr = chip->client->addr, .len = sizeof(on), .buf = on },
	};
	unsigned int val;
	int ret;

	if (!en)
		return field_set(chip, F_BC12_EN, 0);
	ret = regmap_read(chip->map, RT9471_REG_DPDMDET, &val);
	if (ret)
		return ret;
	off[1] = val & ~RT9471_BC12_EN_MASK;
	on[1] = val | RT9471_BC12_EN_MASK;
	ret = i2c_transfer(chip->client->adapter, msgs, ARRAY_SIZE(msgs));
	if (ret < 0)
		return ret;
	return ret == ARRAY_SIZE(msgs) ? 0 : -EIO;
}

static void rt9471_notify(struct rt9471_chip *chip)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(chip->psy); i++)
		power_supply_changed(chip->psy[i]);
}

static void rt9471_report_port(struct rt9471_chip *chip, enum power_supply_usb_type usb)
{
	enum power_supply_type type = POWER_SUPPLY_TYPE_USB;
	unsigned int i;

	if (usb == POWER_SUPPLY_USB_TYPE_CDP)
		type = POWER_SUPPLY_TYPE_USB_CDP;
	else if (usb == POWER_SUPPLY_USB_TYPE_DCP)
		type = POWER_SUPPLY_TYPE_USB_DCP;
	chip->usb_type = usb;
	for (i = 0; i < ARRAY_SIZE(chip->desc); i++)
		WRITE_ONCE(chip->desc[i].type, type);
	rt9471_notify(chip);
}

static int rt9471_release_usb(struct rt9471_chip *chip)
{
	int ret, err;

	cancel_delayed_work(&chip->bc12_work);
	ret = rt9471_restore_lines(chip);
	err = rt9471_bc12(chip, false);
	ret = ret ?: err;
	err = rt9471_phy(chip, false);
	return ret ?: err;
}

static void rt9471_abort(struct rt9471_chip *chip)
{
	chip->generation++;
	if (chip->pending)
		complete_all(&chip->done);
}

static int rt9471_disable_input(struct rt9471_chip *chip)
{
	int ret, err;

	rt9471_abort(chip);
	cancel_delayed_work(&chip->buck_work);
	ret = field_set(chip, F_CHG_EN, 0);
	/* Keep the watchdog armed if the disable transaction failed. */
	if (!ret)
		ret = field_set(chip, F_WDT, 0);
	err = rt9471_release_usb(chip);
	return ret ?: err;
}

static int rt9471_attach(struct rt9471_chip *chip, unsigned int type)
{
	int ret;

	/* Only port 0 exists on X6833B. Higher bits contain the BSP port index. */
	if (type >= ATTACH_TYPE_MAX || type == ATTACH_TYPE_PD)
		return -EINVAL;
	if (type == ATTACH_TYPE_NONE) {
		chip->online = false;
		chip->ffc_done = false;
		ret = rt9471_disable_input(chip);
		if (!ret)
			ret = rt9471_write_value(chip, F_IAICR, 500000);
		chip->faulted = !!ret;
		rt9471_report_port(chip, POWER_SUPPLY_USB_TYPE_UNKNOWN);
		return ret;
	}
	if (chip->otg || chip->blocked || chip->faulted || chip->shipping)
		return -EBUSY;
	if (!chip->online) {
		ret = rt9471_set_sink(chip, false);
		if (ret)
			return ret;
	}
	if (type == ATTACH_TYPE_PD_SDP) {
		rt9471_abort(chip);
		ret = rt9471_release_usb(chip);
		if (ret)
			return ret;
		chip->online = true;
		rt9471_report_port(chip, POWER_SUPPLY_USB_TYPE_SDP);
		return 0;
	}
	if (chip->online)
		return 0;
	ret = field_set(chip, F_HZ, 0);
	if (ret)
		return ret;
	chip->online = true;
	chip->retries = 0;
	chip->bc12_checks = 0;
	mod_delayed_work(system_wq, &chip->bc12_work, 0);
	rt9471_notify(chip);
	return 0;
}

static int rt9471_port_done(struct rt9471_chip *chip);

static void rt9471_bc12_work(struct work_struct *work)
{
	struct rt9471_chip *chip = container_of(to_delayed_work(work), struct rt9471_chip,
					       bc12_work);
	struct device_node *usb;
	bool blocked;
	int ret;

	guard(mutex)(&chip->lock);
	if (!chip->ready || !chip->online || chip->blocked || chip->otg || chip->faulted ||
	    chip->usb_type != POWER_SUPPLY_USB_TYPE_UNKNOWN)
		return;
	/* An IRQ may be missed while USB switches from gadget to detection. */
	if (chip->recovery_usb && chip->phy_charging) {
		ret = rt9471_port_done(chip);
		if (!chip->phy_charging || chip->usb_type != POWER_SUPPLY_USB_TYPE_UNKNOWN)
			return;
		if (!ret && ++chip->bc12_checks < 10) {
			mod_delayed_work(system_wq, &chip->bc12_work, msecs_to_jiffies(200));
			return;
		}
		dev_warn(chip->dev, "BC1.2 incomplete, releasing USB: %d\n", ret);
		rt9471_release_usb(chip);
		return;
	}
	usb = of_parse_phandle(chip->dev->of_node, "usb", 0);
	blocked = of_property_read_bool(usb, "cdp-block");
	of_node_put(usb);
	if (blocked) {
		if (++chip->retries < 200)
			mod_delayed_work(system_wq, &chip->bc12_work, msecs_to_jiffies(100));
		else
			dev_warn(chip->dev, "USB controller still busy\n");
		return;
	}
	ret = rt9471_phy(chip, true);
	if (!ret)
		ret = rt9471_bc12(chip, true);
	if (!ret && chip->recovery_usb) {
		dev_info(chip->dev, "BC1.2 started\n");
		mod_delayed_work(system_wq, &chip->bc12_work, msecs_to_jiffies(200));
	}
	if (ret) {
		rt9471_release_usb(chip);
		dev_err(chip->dev, "BC1.2 start failed: %d\n", ret);
	}
}

static int rt9471_port_done(struct rt9471_chip *chip)
{
	unsigned int stat, port;
	enum power_supply_usb_type usb;
	int ret;

	if (!chip->online || !chip->phy_charging || chip->pending || chip->otg)
		return 0;
	ret = regmap_read(chip->map, RT9471_REG_STAT0, &stat);
	if (ret || !(stat & BIT(RT9471_ST_BC12_DONE_SHIFT)) ||
	    (chip->revision <= 3 && !(stat & RT9471_ST_CHGRDY_MASK)))
		return ret;
	ret = field_get(chip, F_PORT_STAT, &port);
	if (ret)
		return ret;
	if (chip->recovery_usb)
		dev_info(chip->dev, "BC1.2 stat=%02x port=%u\n", stat, port);
	switch (port) {
	case RT9471_PORTSTAT_SDP:
		usb = POWER_SUPPLY_USB_TYPE_SDP;
		break;
	case RT9471_PORTSTAT_CDP:
		usb = POWER_SUPPLY_USB_TYPE_CDP;
		break;
	case RT9471_PORTSTAT_DCP:
	case RT9471_PORTSTAT_APPLE_5W:
	case RT9471_PORTSTAT_APPLE_10W:
	case RT9471_PORTSTAT_APPLE_12W:
	case RT9471_PORTSTAT_SAMSUNG_10W:
		usb = POWER_SUPPLY_USB_TYPE_DCP;
		break;
	default:
		usb = POWER_SUPPLY_USB_TYPE_UNKNOWN;
		break;
	}
	if (usb != POWER_SUPPLY_USB_TYPE_DCP)
		ret = rt9471_release_usb(chip);
	rt9471_report_port(chip, usb);
	return ret;
}

static void rt9471_buck_work(struct work_struct *work)
{
	struct rt9471_chip *chip = container_of(to_delayed_work(work), struct rt9471_chip,
					       buck_work);
	/* Early silicon: do not enter CV tracking while SYS_MIN is asserted. */
	static const struct reg_sequence tail[] = {
		{ RT9471_REG_BUCK_HDEN2, 0xa2 },
		{ RT9471_REG_BUCK_HDEN4, 0x71 },
		{ RT9471_REG_BUCK_HDEN2, 0x22 },
		{ RT9471_REG_BUCK_HDEN1, 0x2d },
	};
	unsigned int stat, sys_min;
	int ret;

	guard(mutex)(&chip->lock);
	if (!chip->ready || chip->revision > 4 || chip->otg || !chip->online || chip->faulted)
		return;
	if (regmap_read(chip->map, RT9471_REG_STAT0, &stat) || !(stat & RT9471_ST_CHGRDY_MASK))
		return;
	if (field_get(chip, F_SYSMIN, &sys_min))
		return;
	ret = rt9471_hidden_begin(chip);
	if (!ret) {
		ret = regmap_write(chip->map, RT9471_REG_BUCK_HDEN4, 0x77);
		if (!ret)
			ret = regmap_write(chip->map, RT9471_REG_BUCK_HDEN1, sys_min ? 0x2d : 0x2f);
		if (!ret) {
			usleep_range(1000, 1100);
			ret = regmap_multi_reg_write(chip->map, tail, ARRAY_SIZE(tail));
		}
		ret = rt9471_hidden_end(chip, ret);
	}
	if (ret) {
		chip->faulted = true;
		rt9471_disable_input(chip);
		dev_err(chip->dev, "buck setup failed: %d\n", ret);
	} else if ((stat & RT9471_ST_CHGDONE_MASK) && !chip->buck_once) {
		chip->buck_once = true;
		mod_delayed_work(system_wq, &chip->buck_work, msecs_to_jiffies(100));
	}
}

static int rt9471_status(struct rt9471_chip *chip, int *status)
{
	unsigned int stat, en;
	int ret;

	if (chip->ffc_done) {
		*status = POWER_SUPPLY_STATUS_FULL;
		return 0;
	}
	if (!chip->online || chip->otg) {
		*status = chip->otg ? POWER_SUPPLY_STATUS_DISCHARGING :
				      POWER_SUPPLY_STATUS_NOT_CHARGING;
		return 0;
	}
	ret = field_get(chip, F_IC_STAT, &stat);
	if (ret)
		return ret;
	ret = field_get(chip, F_CHG_EN, &en);
	if (ret)
		return ret;
	if (stat == RT9471_ICSTAT_CHGDONE)
		*status = POWER_SUPPLY_STATUS_FULL;
	else if (en && stat >= RT9471_ICSTAT_TRICKLECHG && stat <= RT9471_ICSTAT_BGCHG)
		*status = POWER_SUPPLY_STATUS_CHARGING;
	else
		*status = POWER_SUPPLY_STATUS_NOT_CHARGING;
	return 0;
}

static const enum power_supply_property rt9471_props[] = {
	POWER_SUPPLY_PROP_MANUFACTURER, POWER_SUPPLY_PROP_ONLINE, POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT, POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT, POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT,
	POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT, POWER_SUPPLY_PROP_TYPE, POWER_SUPPLY_PROP_USB_TYPE,
	POWER_SUPPLY_PROP_CURRENT_MAX, POWER_SUPPLY_PROP_VOLTAGE_MAX,
};

static enum rt9471_fields rt9471_prop_field(enum power_supply_property prop)
{
	switch (prop) {
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
		return F_CC;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		return F_CV;
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		return F_IAICR;
	case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
		return F_VMIVR;
	case POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT:
		return F_IEOC;
	default:
		return F_MAX_FIELDS;
	}
}

static int rt9471_get_property(struct power_supply *psy, enum power_supply_property prop,
			       union power_supply_propval *val)
{
	struct rt9471_chip *chip = power_supply_get_drvdata(psy);
	enum rt9471_fields id = rt9471_prop_field(prop);
	u32 value;
	int ret;

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODATA;
	if (id != F_MAX_FIELDS) {
		ret = rt9471_read_value(chip, id, &value);
		if (!ret)
			val->intval = value;
		return ret;
	}
	switch (prop) {
	case POWER_SUPPLY_PROP_MANUFACTURER:
		val->strval = "Richtek";
		break;
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = chip->online;
		break;
	case POWER_SUPPLY_PROP_STATUS:
		return rt9471_status(chip, &val->intval);
	case POWER_SUPPLY_PROP_TYPE:
		val->intval = psy->desc->type;
		break;
	case POWER_SUPPLY_PROP_USB_TYPE:
		val->intval = chip->usb_type;
		break;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		if (psy->desc->type != POWER_SUPPLY_TYPE_USB)
			return -ENODATA;
		val->intval = prop == POWER_SUPPLY_PROP_CURRENT_MAX ? 500000 : 5000000;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static int rt9471_set_property(struct power_supply *psy, enum power_supply_property prop,
			       const union power_supply_propval *val)
{
	struct rt9471_chip *chip = power_supply_get_drvdata(psy);
	enum rt9471_fields id = rt9471_prop_field(prop);

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	if (val->intval < 0)
		return -EINVAL;
	if (prop == POWER_SUPPLY_PROP_ONLINE)
		return rt9471_attach(chip, val->intval);
	if (id == F_MAX_FIELDS)
		return -EINVAL;
	if (chip->pending)
		return -EBUSY;
	return rt9471_write_value(chip, id, val->intval);
}

static int rt9471_register_supplies(struct rt9471_chip *chip)
{
	/* V908 userspace reads charger; 6.12 battery, BC1.2 and extcon use primary_chg. */
	static const char * const names[] = { "charger", "primary_chg" };
	struct power_supply_config cfg = {
		.drv_data = chip,
		.of_node = chip->dev->of_node,
		.supplied_to = chip->consumers,
		.num_supplicants = ARRAY_SIZE(chip->consumers),
	};
	unsigned int i;

	chip->consumers[0] = "battery";
	chip->consumers[1] = "mtk-master-charger";
	chip->consumers[2] = "bc12";
	for (i = 0; i < ARRAY_SIZE(names); i++) {
		struct power_supply_desc *desc = &chip->desc[i];

		desc->name = names[i];
		desc->type = POWER_SUPPLY_TYPE_USB;
		desc->properties = rt9471_props;
		desc->num_properties = ARRAY_SIZE(rt9471_props);
		desc->usb_types = BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN) |
			BIT(POWER_SUPPLY_USB_TYPE_SDP) | BIT(POWER_SUPPLY_USB_TYPE_CDP) |
			BIT(POWER_SUPPLY_USB_TYPE_DCP);
		desc->get_property = rt9471_get_property;
		desc->set_property = rt9471_set_property;
		chip->psy[i] = devm_power_supply_register(chip->dev, desc, &cfg);
		if (IS_ERR(chip->psy[i]))
			return PTR_ERR(chip->psy[i]);
		/* Only the OEM supply has external consumers and a DT reference. */
		cfg.of_node = NULL;
		cfg.supplied_to = NULL;
		cfg.num_supplicants = 0;
	}
	return 0;
}

static int rt9471_plug_in(struct charger_device *dev)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	return field_set(chip, F_WDT, 1);
}

static int rt9471_plug_out(struct charger_device *dev)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	return rt9471_attach(chip, ATTACH_TYPE_NONE);
}

static int rt9471_check_bus(struct rt9471_chip *chip)
{
	unsigned int val;
	int ret;

	if (!chip->ready || !chip->online || chip->otg || chip->blocked || chip->faulted)
		return -ENOLINK;
	ret = field_get(chip, F_VBUSGD, &val);
	if (ret || !val)
		return ret ?: -ENOLINK;
	ret = field_get(chip, F_VAC_OV, &val);
	if (ret || val)
		return ret ?: -EOVERFLOW;
	ret = regmap_read(chip->map, RT9471_REG_STAT1, &val);
	return ret ?: (val & RT9471_ST_BATOV_MASK ? -EOVERFLOW : 0);
}

static int rt9471_enable_charging(struct charger_device *dev, bool en)
{
	struct rt9471_chip *chip = charger_get_data(dev);
	unsigned int stat;
	int ret;

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	if (!en) {
		rt9471_abort(chip);
		return field_set(chip, F_CHG_EN, 0);
	}
	if (!chip->online || chip->otg || chip->blocked || chip->ffc_done || chip->faulted)
		return -EPERM;
	if (chip->recovery_usb && chip->usb_type == POWER_SUPPLY_USB_TYPE_UNKNOWN)
		return -ENOLINK;
	ret = rt9471_check_bus(chip);
	if (ret)
		return ret;
	ret = field_get(chip, F_CHG_TMR_EN, &stat);
	if (ret || !stat)
		return ret ?: -EPERM;
	ret = field_get(chip, F_JEITA, &stat);
	if (ret || !stat)
		return ret ?: -EPERM;
	ret = rt9471_read_value(chip, F_CV, &stat);
	if (ret || stat > (chip->recovery_usb ? 4200000 : RT9471_CV_LIMIT))
		return ret ?: -ERANGE;
	ret = field_set(chip, F_WDT, 1);
	if (!ret)
		ret = field_set(chip, F_CHG_EN, 1);
	if (!ret && chip->revision <= 4)
		mod_delayed_work(system_wq, &chip->buck_work, msecs_to_jiffies(100));
	return ret;
}

static int rt9471_is_charging_done(struct charger_device *dev, bool *done)
{
	struct rt9471_chip *chip = charger_get_data(dev);
	int ret, status;

	if (!done)
		return -EINVAL;
	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	ret = rt9471_status(chip, &status);
	if (!ret)
		*done = status == POWER_SUPPLY_STATUS_FULL;
	return ret;
}

static int rt9471_set_ffc_sw_eoc(struct charger_device *dev, bool en)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	chip->ffc_done = en;
	rt9471_notify(chip);
	return 0;
}

static int rt9471_get_flag(struct charger_device *dev, enum rt9471_fields id, bool *value)
{
	struct rt9471_chip *chip = charger_get_data(dev);
	unsigned int v;
	int ret;

	if (!value)
		return -EINVAL;
	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	ret = field_get(chip, id, &v);
	if (!ret)
		*value = !!v;
	return ret;
}

static int rt9471_is_charging_enabled(struct charger_device *dev, bool *en)
{
	return rt9471_get_flag(dev, F_CHG_EN, en);
}

static int rt9471_get_mivr_state(struct charger_device *dev, bool *active)
{
	return rt9471_get_flag(dev, F_ST_MIVR, active);
}

static int rt9471_is_safety_timer_enabled(struct charger_device *dev, bool *en)
{
	return rt9471_get_flag(dev, F_CHG_TMR_EN, en);
}

static int rt9471_enable_safety_timer(struct charger_device *dev, bool en)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	return en ? field_set(chip, F_CHG_TMR_EN, 1) : -EPERM;
}

static int rt9471_enable_te(struct charger_device *dev, bool en)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	return chip->ready ? field_set(chip, F_TE, en) : -ENODEV;
}

static int rt9471_reset_eoc_state(struct charger_device *dev)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	return chip->ready ? regmap_field_force_write(chip->field[F_EOC_RST], 1) : -ENODEV;
}

static int rt9471_kick_wdt(struct charger_device *dev)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	return chip->ready ? regmap_field_force_write(chip->field[F_WDT_RST], 1) : -ENODEV;
}

static int rt9471_event(struct charger_device *dev, u32 event, u32 args)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	rt9471_notify(chip);
	return 0;
}

#define RT9471_PARAM(_name, _field) \
static const enum rt9471_fields rt9471_field_##_name = _field; \
static int rt9471_get_##_name(struct charger_device *dev, u32 *val) \
{ \
	struct rt9471_chip *chip = charger_get_data(dev); \
	guard(mutex)(&chip->lock); \
	if (!val) \
		return -EINVAL; \
	return chip->ready ? rt9471_read_value(chip, rt9471_field_##_name, val) : -ENODEV; \
} \
static int rt9471_set_##_name(struct charger_device *dev, u32 val) \
{ \
	struct rt9471_chip *chip = charger_get_data(dev); \
	guard(mutex)(&chip->lock); \
	if (!chip->ready) \
		return -ENODEV; \
	return chip->pending ? -EBUSY : rt9471_write_value(chip, rt9471_field_##_name, val); \
}

RT9471_PARAM(mivr, F_VMIVR)
RT9471_PARAM(ichg, F_CC)
RT9471_PARAM(aicr, F_IAICR)
RT9471_PARAM(ieoc, F_IEOC)
RT9471_PARAM(cv, F_CV)

static int rt9471_get_min_aicr(struct charger_device *dev, u32 *ua)
{
	if (!ua)
		return -EINVAL;
	*ua = RT9471_AICR_MIN;
	return 0;
}

static int rt9471_get_min_ichg(struct charger_device *dev, u32 *ua)
{
	if (!ua)
		return -EINVAL;
	*ua = RT9471_ICHG_MIN;
	return 0;
}

static int rt9471_hz_request(struct charger_device *dev, bool force, bool en)
{
	struct rt9471_chip *chip = charger_get_data(dev);
	bool blocked;
	int ret;

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	if (chip->otg && en)
		return -EBUSY;
	blocked = en || (force ? chip->path_disabled : chip->force_hz);
	ret = field_set(chip, F_HZ, blocked);
	if (!ret) {
		if (force)
			chip->force_hz = en;
		else
			chip->path_disabled = en;
		chip->blocked = blocked;
		if (blocked)
			rt9471_abort(chip);
	}
	return ret;
}

static int rt9471_enable_hz_ext(struct charger_device *dev, bool en)
{
	return rt9471_hz_request(dev, true, en);
}

static int rt9471_enable_powerpath(struct charger_device *dev, bool en)
{
	return rt9471_hz_request(dev, false, !en);
}

static int rt9471_is_powerpath_enabled(struct charger_device *dev, bool *en)
{
	int ret = rt9471_get_flag(dev, F_HZ, en);

	if (!ret)
		*en = !*en;
	return ret;
}

static int rt9471_enable_chg_type_det(struct charger_device *dev, bool en)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	return rt9471_attach(chip, en ? ATTACH_TYPE_TYPEC : ATTACH_TYPE_NONE);
}

static int rt9471_otg(struct rt9471_chip *chip, bool en)
{
	unsigned int state;
	int ret;

	if (!chip->ready)
		return -ENODEV;
	if (en) {
		if (chip->online || chip->blocked || chip->pending || chip->shipping ||
		    chip->faulted)
			return -EBUSY;
		ret = field_get(chip, F_VBUSGD, &state);
		if (ret || state)
			return ret ?: -EBUSY;
		ret = field_set(chip, F_CHG_EN, 0);
		if (!ret)
			ret = rt9471_set_sink(chip, false);
		if (!ret)
			ret = field_set(chip, F_WDT, 0);
		if (ret)
			return ret;
	}
	ret = field_set(chip, F_OTG_EN, en);
	if (!ret) {
		chip->otg = en;
		rt9471_notify(chip);
	}
	return ret;
}

static int rt9471_enable_otg(struct charger_device *dev, bool en)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	return rt9471_otg(chip, en);
}

static int rt9471_get_boost_status(struct charger_device *dev)
{
	struct rt9471_chip *chip = charger_get_data(dev);
	unsigned int stat;
	int ret;

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	ret = field_get(chip, F_IC_STAT, &stat);
	return ret ?: (stat == RT9471_ICSTAT_OTG);
}

static int rt9471_enable_discharge(struct charger_device *dev, bool en)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	if (en && (chip->otg || chip->online))
		return -EBUSY;
	return rt9471_set_sink(chip, en);
}

static int rt9471_pfm_enable(struct charger_device *dev, bool en)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	return regmap_update_bits(chip->map, RT9471_REG_FUNCTION, BIT(3), en ? BIT(3) : 0);
}

static const unsigned int rt9471_otgcc[] = { 500000, 1200000 };

static int rt9471_set_boost_current_limit(struct charger_device *dev, u32 ua)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	if (ua != rt9471_otgcc[0] && ua != rt9471_otgcc[1])
		return -ERANGE;
	return field_set(chip, F_OTG_CC, ua == rt9471_otgcc[1]);
}

static int rt9471_set_boost_voltage_limit(struct charger_device *dev, u32 uv)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	return rt9471_write_value(chip, F_OTG_CV, uv);
}

/* The Type-C policy owns VBUS switching through charger_dev_enable_otg(). */
static const struct regulator_ops rt9471_otg_ops = {
	.list_voltage = regulator_list_voltage_linear,
	.get_voltage_sel = regulator_get_voltage_sel_regmap,
	.set_voltage_sel = regulator_set_voltage_sel_regmap,
	.get_current_limit = regulator_get_current_limit_regmap,
	.set_current_limit = regulator_set_current_limit_regmap,
};

static const struct regulator_desc rt9471_vbus_desc = {
	.name = "usb-otg-vbus",
	.of_match = "usb-otg-vbus",
	.regulators_node = "rt9471",
	.owner = THIS_MODULE,
	.type = REGULATOR_VOLTAGE,
	.ops = &rt9471_otg_ops,
	.min_uV = 4850000,
	.uV_step = 150000,
	.n_voltages = 4,
	.vsel_reg = RT9471_REG_OTGCFG,
	.vsel_mask = RT9471_OTGCV_MASK,
	.curr_table = rt9471_otgcc,
	.n_current_limits = ARRAY_SIZE(rt9471_otgcc),
	.csel_reg = RT9471_REG_OTGCFG,
	.csel_mask = BIT(RT9471_OTGCC_SHIFT),
};

static int rt9471_check_dcp(struct rt9471_chip *chip)
{
	if (chip->usb_type != POWER_SUPPLY_USB_TYPE_DCP || !chip->phy_charging)
		return -EPERM;
	return rt9471_check_bus(chip);
}

/* Called with lock held. Detach and teardown must be able to interrupt a wait. */
static int rt9471_wait(struct rt9471_chip *chip, unsigned int ms, bool expect_irq)
{
	unsigned int generation = chip->generation;
	unsigned long result;

	mutex_unlock(&chip->lock);
	result = wait_for_completion_timeout(&chip->done, msecs_to_jiffies(ms));
	mutex_lock(&chip->lock);
	if (generation != chip->generation || !chip->ready)
		return -ECANCELED;
	if (expect_irq && !result)
		return -ETIMEDOUT;
	return rt9471_check_bus(chip);
}

#define RT9471_DP_DELAY	32

static int rt9471_dp_0_6(struct rt9471_chip *chip, bool hvdcp)
{
	int ret;

	if (chip->pending)
		return -EBUSY;
	ret = rt9471_check_dcp(chip);
	if (ret)
		return ret;
	chip->pending = RT9471_DP_DELAY;
	reinit_completion(&chip->done);
	ret = rt9471_bc12(chip, false);
	if (!ret)
		ret = rt9471_wait(chip, 500, false);
	if (!ret)
		ret = rt9471_bc12(chip, true);
	if (!ret)
		ret = field_set(chip, F_DP0P6, 1);
	if (!ret && hvdcp)
		ret = rt9471_wait(chip, 1800, false);
	if (ret && ret != -ECANCELED)
		rt9471_restore_lines(chip);
	chip->pending = 0;
	return ret;
}

static int rt9471_hvdcp20_set_dp_0_6_v(struct charger_device *dev)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	return rt9471_dp_0_6(chip, true);
}

static int rt9471_hvdcp20_set_dp_3_0_v(struct charger_device *dev, bool en)
{
	struct rt9471_chip *chip = charger_get_data(dev);
	int ret;

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	if (chip->pending)
		return -EBUSY;
	ret = en ? rt9471_check_dcp(chip) : 0;
	return ret ?: gpiod_direction_output_raw(chip->dp, en);
}

static int rt9471_set_dm(struct charger_device *dev, enum dpdm_ctrl_status status)
{
	struct rt9471_chip *chip = charger_get_data(dev);
	int ret;

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	if (chip->pending)
		return -EBUSY;
	switch (status) {
	case DPDM_CTRL_HZ:
		return rt9471_set_dm_0_6_v(chip, false);
	case DPDM_CTRL_0_6V:
		ret = rt9471_check_dcp(chip);
		return ret ?: rt9471_set_dm_0_6_v(chip, true);
	default:
		return -EOPNOTSUPP;
	}
}

static int rt9471_hvdcp20_set_dm_0_6_v(struct charger_device *dev)
{
	return rt9471_set_dm(dev, DPDM_CTRL_0_6V);
}

static int rt9471_set_dp(struct charger_device *dev, enum dpdm_ctrl_status status)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	if (chip->pending)
		return -EBUSY;
	switch (status) {
	case DPDM_CTRL_HZ:
		return field_set(chip, F_DP0P6, 0);
	case DPDM_CTRL_0_6V:
		return rt9471_dp_0_6(chip, false);
	default:
		return -EOPNOTSUPP;
	}
}

static int rt9471_hvdcp20_set_dp_dm_recover(struct charger_device *dev)
{
	struct rt9471_chip *chip = charger_get_data(dev);

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	rt9471_abort(chip);
	return rt9471_restore_lines(chip);
}

static int rt9471_tc30_gpio_enable(struct charger_device *dev, bool en)
{
	struct rt9471_chip *chip = charger_get_data(dev);
	int ret;

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	if (chip->pending)
		return -EBUSY;
	ret = en ? rt9471_check_dcp(chip) : 0;
	return ret ?: rt9471_lines(chip, en, en);
}

static int rt9471_run_aicc(struct charger_device *dev, u32 *ua)
{
	struct rt9471_chip *chip = charger_get_data(dev);
	unsigned int limit, mivr, result;
	int ret, err;

	if (!ua)
		return -EINVAL;
	guard(mutex)(&chip->lock);
	if (chip->revision < 4)
		return -EOPNOTSUPP;
	if (chip->pending)
		return -EBUSY;
	ret = rt9471_check_bus(chip);
	if (ret)
		return ret;
	ret = field_get(chip, F_ST_MIVR, &mivr);
	if (ret)
		return ret;
	if (!mivr)
		return rt9471_read_value(chip, F_IAICR, ua);
	ret = field_get(chip, F_IAICR, &limit);
	if (ret)
		return ret;
	chip->pending = IRQ_AICC;
	reinit_completion(&chip->done);
	ret = field_set(chip, F_AICC_EN, 1);
	if (!ret)
		ret = rt9471_wait(chip, 1000, true);
	if (!ret)
		ret = rt9471_read_value(chip, F_IAICR, &result);
	err = field_set(chip, F_AICC_EN, 0);
	ret = ret ?: err;
	err = field_set(chip, F_IAICR, chip->online && !chip->faulted ? limit : 10);
	chip->pending = 0;
	if (!ret && !err)
		*ua = result;
	return ret ?: err;
}

static int rt9471_pump_express(struct charger_device *dev, bool pe20, u32 code)
{
	struct rt9471_chip *chip = charger_get_data(dev);
	unsigned int enabled;
	int ret, err;

	guard(mutex)(&chip->lock);
	if (chip->revision < 4)
		return -EOPNOTSUPP;
	if (chip->pending)
		return -EBUSY;
	ret = rt9471_check_dcp(chip);
	if (ret)
		return ret;
	/* The board's charging policy must already have enabled the power path. */
	ret = field_get(chip, F_CHG_EN, &enabled);
	if (ret || !enabled)
		return ret ?: -EPERM;
	/* Replace the entire request: PE1 INC and PE2 voltage are mutually exclusive. */
	ret = regmap_update_bits(chip->map, RT9471_REG_PUMPEXP, GENMASK(6, 0),
				 pe20 ? BIT(RT9471_PE_SEL_SHIFT) | code :
				 code << RT9471_PE10_INC_SHIFT);
	if (ret)
		return ret;
	chip->pending = IRQ_PE;
	reinit_completion(&chip->done);
	ret = field_set(chip, F_PE_EN, 1);
	if (!ret)
		ret = rt9471_wait(chip, pe20 ? 1400 : 2800, true);
	err = field_set(chip, F_PE_EN, 0);
	chip->pending = 0;
	return ret ?: err;
}

static int rt9471_send_ta_current_pattern(struct charger_device *dev, bool inc)
{
	return rt9471_pump_express(dev, false, inc);
}

static int rt9471_send_ta20_current_pattern(struct charger_device *dev, u32 uv)
{
	unsigned int code;

	if (uv < RT9471_PE20_CODE_MIN || uv >= RT9471_VBUS_OVP || uv % RT9471_PE20_CODE_STEP)
		return -ERANGE;
	linear_range_get_selector_within(&rt9471_ranges[F_PE20_CODE], uv, &code);
	return rt9471_pump_express(dev, true, code);
}

static int rt9471_enable_cable_drop_comp(struct charger_device *dev, bool en)
{
	if (en)
		return -EOPNOTSUPP;
	return rt9471_pump_express(dev, true, RT9471_PE20_CODE_IR_COMPEN_MASK);
}

static int rt9471_set_pe20_efficiency_table(struct charger_device *dev)
{
	/* No per-adapter efficiency table is supplied by this IC on V908. */
	return -EOPNOTSUPP;
}

static int rt9471_reset_ta(struct charger_device *dev)
{
	struct rt9471_chip *chip = charger_get_data(dev);
	unsigned int limit;
	int ret, err;

	guard(mutex)(&chip->lock);
	if (chip->revision < 4)
		return -EOPNOTSUPP;
	if (chip->pending)
		return -EBUSY;
	ret = rt9471_check_bus(chip);
	if (ret)
		return ret;
	ret = field_get(chip, F_IAICR, &limit);
	if (ret)
		return ret;
	ret = rt9471_write_value(chip, F_IAICR, RT9471_AICR_MIN);
	if (ret)
		return ret;
	chip->pending = RT9471_DP_DELAY;
	reinit_completion(&chip->done);
	ret = rt9471_wait(chip, 250, false);
	err = field_set(chip, F_IAICR, chip->online && !chip->faulted ? limit : 10);
	chip->pending = 0;
	return ret ?: err;
}

static int rt9471_dump_registers(struct charger_device *dev)
{
	struct rt9471_chip *chip = charger_get_data(dev);
	u8 regs[RT9471_REG_STAT3 + 1];
	int ret;

	guard(mutex)(&chip->lock);
	if (!chip->ready)
		return -ENODEV;
	/* Skip the clear-on-read interrupt banks. */
	ret = regmap_bulk_read(chip->map, RT9471_REG_OTGCFG, regs, sizeof(regs));
	if (!ret)
		dev_dbg(chip->dev, "control and status: %*ph\n", (int)sizeof(regs), regs);
	return ret;
}

static const struct charger_ops rt9471_ops = {
	.plug_in = rt9471_plug_in,
	.plug_out = rt9471_plug_out,
	.enable = rt9471_enable_charging,
	.is_enabled = rt9471_is_charging_enabled,
	.enable_chip = rt9471_enable_powerpath,
	.is_chip_enabled = rt9471_is_powerpath_enabled,
	.get_charging_current = rt9471_get_ichg,
	.set_charging_current = rt9471_set_ichg,
	.get_min_charging_current = rt9471_get_min_ichg,
	.set_constant_voltage = rt9471_set_cv,
	.get_constant_voltage = rt9471_get_cv,
	.get_input_current = rt9471_get_aicr,
	.set_input_current = rt9471_set_aicr,
	.get_min_input_current = rt9471_get_min_aicr,
	.get_eoc_current = rt9471_get_ieoc,
	.set_eoc_current = rt9471_set_ieoc,
	.kick_wdt = rt9471_kick_wdt,
	.event = rt9471_event,
	.send_ta_current_pattern = rt9471_send_ta_current_pattern,
	.send_ta20_current_pattern = rt9471_send_ta20_current_pattern,
	.reset_ta = rt9471_reset_ta,
	.enable_cable_drop_comp = rt9471_enable_cable_drop_comp,
	.set_mivr = rt9471_set_mivr,
	.get_mivr = rt9471_get_mivr,
	.get_mivr_state = rt9471_get_mivr_state,
	.is_powerpath_enabled = rt9471_is_powerpath_enabled,
	.enable_powerpath = rt9471_enable_powerpath,
	.is_safety_timer_enabled = rt9471_is_safety_timer_enabled,
	.enable_safety_timer = rt9471_enable_safety_timer,
	.enable_termination = rt9471_enable_te,
	.enable_otg = rt9471_enable_otg,
	.enable_discharge = rt9471_enable_discharge,
	.set_boost_current_limit = rt9471_set_boost_current_limit,
	.enable_chg_type_det = rt9471_enable_chg_type_det,
	.run_aicl = rt9471_run_aicc,
	.reset_eoc_state = rt9471_reset_eoc_state,
	.is_charging_done = rt9471_is_charging_done,
	.set_pe20_efficiency_table = rt9471_set_pe20_efficiency_table,
	.dump_registers = rt9471_dump_registers,
	.enable_hz = rt9471_enable_hz_ext,
};

static const struct tran_charger_ops rt9471_tran_ops = {
	.set_boost_voltage = rt9471_set_boost_voltage_limit,
	.set_ffc_sw_eoc = rt9471_set_ffc_sw_eoc,
	.set_dp_0_6_v = rt9471_hvdcp20_set_dp_0_6_v,
	.set_dp_3_0_v = rt9471_hvdcp20_set_dp_3_0_v,
	.set_dm_0_6_v = rt9471_hvdcp20_set_dm_0_6_v,
	.set_dm_dp_dm_recover = rt9471_hvdcp20_set_dp_dm_recover,
	.set_tc30_gpio_enable = rt9471_tc30_gpio_enable,
	.set_dp = rt9471_set_dp,
	.set_dm = rt9471_set_dm,
	.get_boost_status = rt9471_get_boost_status,
	.set_pfm_mode = rt9471_pfm_enable,
};

static int rt9471_irq_locked(struct rt9471_chip *chip, u32 *events)
{
	u8 data[RT9471_IRQ_BYTES];
	u32 evt = 0;
	unsigned int i, ov;
	int ret;

	ret = regmap_bulk_read(chip->map, RT9471_REG_IRQ0, data, sizeof(data));
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(data); i++)
		evt |= (u32)(data[i] & ~chip->mask[i]) << (8 * i);
	*events = evt;
	if (evt & BIT(IRQ_VAC_OV)) {
		ret = field_get(chip, F_VAC_OV, &ov);
		chip->chg->noti.vbusov_stat = ret || ov;
	}
	if (evt & BIT(IRQ_OTG_FAULT)) {
		int err = rt9471_otg(chip, false);

		ret = ret ?: err;
	}
	if ((evt & (BIT(IRQ_BATOV) | BIT(IRQ_TIMEOUT))) || chip->chg->noti.vbusov_stat) {
		int err;

		chip->faulted = true;
		err = rt9471_disable_input(chip);
		rt9471_notify(chip);
		return ret ?: err;
	}
	if (evt & BIT(IRQ_WDT))
		ret = regmap_field_force_write(chip->field[F_WDT_RST], 1);
	if (chip->pending == IRQ_AICC || chip->pending == IRQ_PE) {
		if (evt & BIT(chip->pending))
			complete(&chip->done);
	}
	if (evt & (BIT(IRQ_BC12_DONE) | BIT(IRQ_CHG_RDY)))
		ret = ret ?: rt9471_port_done(chip);
	if (evt & (BIT(IRQ_CHG_DONE) | BIT(IRQ_CHG_RDY))) {
		if (chip->revision <= 4) {
			chip->buck_once = false;
			mod_delayed_work(system_wq, &chip->buck_work, msecs_to_jiffies(100));
		}
	}
	if (evt & (BIT(IRQ_RECHG) | BIT(IRQ_CHG_DONE) | BIT(IRQ_MIVR)))
		rt9471_notify(chip);
	return ret;
}

static irqreturn_t rt9471_irq_handler(int irq, void *data)
{
	struct rt9471_chip *chip = data;
	u32 events = 0;
	int ret;

	pm_stay_awake(chip->dev);
	mutex_lock(&chip->lock);
	ret = chip->ready ? rt9471_irq_locked(chip, &events) : 0;
	mutex_unlock(&chip->lock);
	if (ret)
		dev_err_ratelimited(chip->dev, "interrupt status: %d\n", ret);
	/* Notifiers can re-enter charger operations. Keep them outside the mutex. */
	if (events & BIT(IRQ_BATOV))
		charger_dev_notify(chip->chg, CHARGER_DEV_NOTIFY_BAT_OVP);
	if (events & BIT(IRQ_TIMEOUT))
		charger_dev_notify(chip->chg, CHARGER_DEV_NOTIFY_SAFETY_TIMEOUT);
	if (events & BIT(IRQ_OTG_FAULT))
		charger_dev_notify(chip->chg, CHARGER_DEV_NOTIFY_OTG_FAULT);
	if (events & BIT(IRQ_VAC_OV))
		charger_dev_notify(chip->chg, CHARGER_DEV_NOTIFY_VBUS_OVP);
	pm_relax(chip->dev);
	return IRQ_HANDLED;
}

static bool rt9471_matches(struct device_node *np, const char *key, u32 expected)
{
	u32 value;

	return of_property_count_u32_elems(np, key) == 1 &&
		!of_property_read_u32(np, key, &value) && value == expected;
}

static int rt9471_parse_board(struct rt9471_chip *chip)
{
	struct device_node *parent = chip->dev->of_node;
	struct device_node *np __free(device_node) = of_get_child_by_name(parent, "rt9471");
	struct device_node *reg __free(device_node) = of_get_child_by_name(np, "usb-otg-vbus");
	struct device_node *usb __free(device_node) = of_parse_phandle(parent, "usb", 0);
	const char *str;
	unsigned int i, total = 0;
	u8 addr;

	if (!of_device_is_available(np) || !of_device_is_available(reg) ||
	    !of_device_is_available(usb) || !rt9471_matches(parent, "reg", RT9471_DEVICE_ADDR) ||
	    of_property_read_u8(np, "rm-dev-addr", &addr) || addr != RT9471_DEVICE_ADDR ||
	    of_property_read_string(np, "chg_name", &str) || strcmp(str, "primary_chg") ||
	    of_property_read_string(np, "chg_alias_name", &str) || strcmp(str, "rt9471_chg") ||
	    !of_property_read_bool(np, "en_safe_tmr") || !of_property_read_bool(np, "en_te") ||
	    !of_property_read_bool(np, "en_qon_rst"))
		return -EINVAL;
	for (i = 0; i < ARRAY_SIZE(rt9471_required); i++) {
		if (!rt9471_matches(np, rt9471_required[i].name, rt9471_required[i].value))
			return dev_err_probe(chip->dev, -EINVAL, "invalid %s\n",
					     rt9471_required[i].name);
	}
	if (of_property_read_string(reg, "regulator-name", &str) || strcmp(str, "usb-otg-vbus") ||
	    !rt9471_matches(reg, "regulator-min-microvolt", 4850000) ||
	    !rt9471_matches(reg, "regulator-max-microvolt", 5300000) ||
	    !rt9471_matches(reg, "regulator-min-microamp", 500000) ||
	    !rt9471_matches(reg, "regulator-max-microamp", 1200000))
		return -EINVAL;
	memset(chip->mask, 0xff, sizeof(chip->mask));
	for (i = 0; i < ARRAY_SIZE(rt9471_irqs); i++) {
		if (!rt9471_irqs[i])
			continue;
		if (of_property_match_string(np, "interrupt-names", rt9471_irqs[i]) < 0)
			return -EINVAL;
		chip->mask[i / 8] &= ~BIT(i % 8);
		total++;
	}
	return of_property_count_strings(np, "interrupt-names") == total ? 0 : -EINVAL;
}

/* The shipping DT uses literal *_gpio property names, without -gpios suffixes. */
static int rt9471_gpio(struct rt9471_chip *chip, const char *name, struct gpio_desc **out)
{
	int gpio = of_get_named_gpio(chip->dev->of_node, name, 0);
	int ret;

	if (gpio < 0)
		return gpio;
	ret = devm_gpio_request_one(chip->dev, gpio, GPIOF_OUT_INIT_LOW, name);
	if (ret)
		return ret;
	*out = gpio_to_desc(gpio);
	return *out ? 0 : -ENODEV;
}

static const u8 rt9471_mask_all[RT9471_IRQ_BYTES] = { 0xff, 0xff, 0xff, 0xff };

static int rt9471_init_hw(struct rt9471_chip *chip)
{
	/* The verified 115SP08 limits, expressed as RT9471 register selectors. */
	static const struct {
		enum rt9471_fields id;
		u8 sel;
	} init[] = {
		{ F_CHG_EN, 0 }, { F_OTG_EN, 0 }, { F_WDT, 0 }, { F_AUTO_AICR_EN, 0 },
		{ F_AICC_EN, 0 }, { F_PE_EN, 0 },
		{ F_VAC_OVP, 3 }, { F_VMIVR, 5 }, { F_IAICR, 10 }, { F_CV, 55 },
		{ F_CC, 30 }, { F_IEOC, 6 }, { F_CHG_TMR, 1 }, { F_VMIVR_TRACK, 0 },
		{ F_CHG_TMR_EN, 1 }, { F_TE, 1 }, { F_JEITA, 1 }, { F_DIS_I2C_TO, 0 },
		{ F_QONRST, 1 }, { F_BC12_EN, 0 }, { F_DP0P6, 0 }, { F_HZ, 0 },
	};
	u8 events[RT9471_IRQ_BYTES];
	unsigned int i, val;
	int ret;

	guard(mutex)(&chip->lock);
	ret = regmap_bulk_write(chip->map, RT9471_REG_MASK0, rt9471_mask_all, sizeof(events));
	if (ret)
		return ret;
	ret = regmap_bulk_read(chip->map, RT9471_REG_IRQ0, events, sizeof(events));
	if (ret)
		return ret;
	/* No register reset: the IC's reset default can enable the charge path. */
	for (i = 0; i < ARRAY_SIZE(init); i++) {
		unsigned int sel = init[i].sel;

		if (chip->recovery_usb && init[i].id == F_CV)
			sel = 30;
		if (chip->recovery_usb && init[i].id == F_CC)
			sel = 10;
		ret = field_set(chip, init[i].id, sel);
		if (ret)
			return ret;
	}
	ret = regmap_field_force_write(chip->field[F_EOC_RST], 1);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(init); i++) {
		ret = field_get(chip, init[i].id, &val);
		if (ret || val != (chip->recovery_usb && init[i].id == F_CV ? 30 :
				   chip->recovery_usb && init[i].id == F_CC ? 10 : init[i].sel))
			return ret ?: -EIO;
	}
	ret = rt9471_hidden_begin(chip);
	if (ret)
		return ret;
	ret = field_get(chip, F_CHIP_REV, &chip->revision);
	if (!ret && chip->revision <= 3)
		ret = field_set(chip, F_OTG_RES_COMP, 1);
	return rt9471_hidden_end(chip, ret);
}

static ssize_t shipping_mode_store(struct device *dev, struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct rt9471_chip *chip = dev_get_drvdata(dev);
	unsigned int value;

	if (kstrtouint(buf, 10, &value) || value != 5526789)
		return -EINVAL;
	scoped_guard(mutex, &chip->lock) {
		if (!chip->ready || chip->online || chip->otg || chip->pending)
			return -EBUSY;
		chip->shipping = true;
	}
	orderly_poweroff(true);
	return count;
}
static DEVICE_ATTR_WO(shipping_mode);

static ssize_t recovery_status_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct rt9471_chip *chip = dev_get_drvdata(dev);
	u8 regs[20];
	int ret;

	guard(mutex)(&chip->lock);
	if (!chip->ready || !chip->recovery_usb)
		return -ENODEV;
	/* 00..13 are configuration/status. Never consume the IRQ registers. */
	ret = regmap_bulk_read(chip->map, 0, regs, sizeof(regs));
	if (ret)
		return ret;
	return sysfs_emit(buf, "online=%d blocked=%d fault=%d phy=%d usb=%u regs00-13=%20ph\n",
		chip->online, chip->blocked, chip->faulted, chip->phy_charging, chip->usb_type, regs);
}
static DEVICE_ATTR_RO(recovery_status);

static struct attribute *rt9471_attrs[] = {
	&dev_attr_shipping_mode.attr,
	&dev_attr_recovery_status.attr,
	NULL,
};
ATTRIBUTE_GROUPS(rt9471);

static void rt9471_stop(struct rt9471_chip *chip, bool poweroff)
{
	int ret;

	scoped_guard(mutex, &chip->lock) {
		if (chip->stopping)
			return;
		chip->stopping = true;
		chip->ready = false;
		rt9471_abort(chip);
	}
	if (chip->irq_wake)
		disable_irq_wake(chip->irq);
	if (chip->irq_active)
		disable_irq(chip->irq);
	device_init_wakeup(chip->dev, false);
	if (!IS_ERR_OR_NULL(chip->chg))
		charger_device_unregister(chip->chg);
	cancel_delayed_work_sync(&chip->bc12_work);
	cancel_delayed_work_sync(&chip->buck_work);
	guard(mutex)(&chip->lock);
	regmap_bulk_write(chip->map, RT9471_REG_MASK0, rt9471_mask_all, RT9471_IRQ_BYTES);
	ret = regmap_update_bits(chip->map, RT9471_REG_FUNCTION,
				 RT9471_OTG_EN_MASK | BIT(RT9471_CHG_EN_SHIFT), 0);
	if (!ret)
		field_set(chip, F_WDT, 0);
	rt9471_release_usb(chip);
	if (!ret && poweroff && chip->shipping && system_state == SYSTEM_POWER_OFF)
		regmap_update_bits(chip->map, RT9471_REG_FUNCTION,
				   RT9471_BATFETDIS_MASK | RT9471_HZ_MASK,
				   RT9471_BATFETDIS_MASK | RT9471_HZ_MASK);
}

static int rt9471_probe(struct i2c_client *client)
{
	static const struct regmap_config config = {
		.reg_bits = 8, .val_bits = 8, .max_register = RT9471_REG_MAX,
	};
	static const struct charger_properties props = { .alias_name = "rt9471_chg" };
	struct device *dev = &client->dev;
	struct regulator_config cfg = { .dev = dev };
	struct rt9471_chip *chip;
	u8 mask[RT9471_IRQ_BYTES];
	unsigned int id, i;
	int ret;

	if (!dev->of_node || client->addr != RT9471_DEVICE_ADDR || client->irq <= 0 ||
	    !i2c_check_functionality(client->adapter, I2C_FUNC_I2C))
		return -ENODEV;
	chip = devm_kzalloc(dev, sizeof(*chip), GFP_KERNEL);
	if (!chip)
		return -ENOMEM;
	chip->dev = dev;
	chip->recovery_usb = of_property_read_bool(dev->of_node, "infinix,recovery-usb");
	chip->client = client;
	chip->irq = client->irq;
	mutex_init(&chip->lock);
	init_completion(&chip->done);
	INIT_DELAYED_WORK(&chip->bc12_work, rt9471_bc12_work);
	INIT_DELAYED_WORK(&chip->buck_work, rt9471_buck_work);
	i2c_set_clientdata(client, chip);
	ret = rt9471_parse_board(chip);
	if (ret)
		return dev_err_probe(dev, ret, "invalid X6833B charger description\n");
	chip->map = devm_regmap_init_i2c(client, &config);
	if (IS_ERR(chip->map))
		return PTR_ERR(chip->map);
	ret = regmap_read(chip->map, RT9471_REG_INFO, &id);
	if (ret)
		return ret;
	id = (id & RT9471_DEVID_MASK) >> RT9471_DEVID_SHIFT;
	/* This board routes BC1.2 through the switching charger. */
	if (id != RT9471D_DEVID && id != RT9470D_DEVID)
		return dev_err_probe(dev, -ENODEV, "unsupported BC1.2 device %x\n", id);
	for (i = 0; i < F_MAX_FIELDS; i++) {
		chip->field[i] = devm_regmap_field_alloc(dev, chip->map, rt9471_reg_fields[i]);
		if (IS_ERR(chip->field[i]))
			return PTR_ERR(chip->field[i]);
	}
	chip->usb_phy = devm_phy_get(dev, "usb2-phy");
	if (IS_ERR(chip->usb_phy))
		return dev_err_probe(dev, PTR_ERR(chip->usb_phy), "USB2 PHY\n");
	ret = devm_request_threaded_irq(dev, chip->irq, NULL, rt9471_irq_handler,
					IRQF_ONESHOT | IRQF_NO_AUTOEN, dev_name(dev), chip);
	if (ret)
		return dev_err_probe(dev, ret, "cannot request IRQ\n");
	ret = rt9471_gpio(chip, "hvdcp20_dp_gpio", &chip->dp);
	if (!ret)
		ret = rt9471_gpio(chip, "tc30_dm_gpio", &chip->dm);
	if (ret)
		return dev_err_probe(dev, ret, "DP/DM GPIOs\n");
	ret = rt9471_init_hw(chip);
	if (ret)
		goto stop;
	cfg.driver_data = chip;
	cfg.regmap = chip->map;
	chip->vbus = devm_regulator_register(dev, &rt9471_vbus_desc, &cfg);
	if (IS_ERR(chip->vbus)) {
		ret = PTR_ERR(chip->vbus);
		goto stop;
	}
	ret = rt9471_register_supplies(chip);
	if (ret)
		goto stop;
	ret = device_init_wakeup(dev, true);
	if (ret)
		goto stop;
	chip->chg = tran_charger_device_register("primary_chg", dev, chip, &rt9471_ops,
						 &props, &rt9471_tran_ops);
	if (IS_ERR(chip->chg)) {
		ret = PTR_ERR(chip->chg);
		goto stop;
	}
	ret = regmap_bulk_write(chip->map, RT9471_REG_MASK0, chip->mask, sizeof(chip->mask));
	if (ret)
		goto stop;
	ret = regmap_bulk_read(chip->map, RT9471_REG_MASK0, mask, sizeof(mask));
	if (ret || memcmp(mask, chip->mask, sizeof(mask))) {
		ret = ret ?: -EIO;
		goto stop;
	}
	scoped_guard(mutex, &chip->lock) {
		chip->ready = true;
		chip->irq_active = true;
	}
	enable_irq(chip->irq);
	rt9471_notify(chip);
	dev_info(dev, "RT9471 primary charger ready, ID %x revision %u\n", id, chip->revision);
	return 0;
stop:
	rt9471_stop(chip, false);
	return dev_err_probe(dev, ret, "charger initialization failed\n");
}

static void rt9471_remove(struct i2c_client *client)
{
	rt9471_stop(i2c_get_clientdata(client), false);
}

static void rt9471_shutdown(struct i2c_client *client)
{
	rt9471_stop(i2c_get_clientdata(client), true);
}

static int rt9471_suspend(struct device *dev)
{
	struct rt9471_chip *chip = dev_get_drvdata(dev);
	int ret;

	if (device_may_wakeup(dev)) {
		ret = enable_irq_wake(chip->irq);
		if (ret)
			return ret;
		chip->irq_wake = true;
	}
	disable_irq(chip->irq);
	return 0;
}

static int rt9471_resume(struct device *dev)
{
	struct rt9471_chip *chip = dev_get_drvdata(dev);
	int ret = 0;

	enable_irq(chip->irq);
	if (chip->irq_wake) {
		ret = disable_irq_wake(chip->irq);
		if (!ret)
			chip->irq_wake = false;
	}
	return ret;
}

static DEFINE_SIMPLE_DEV_PM_OPS(rt9471_pm_ops, rt9471_suspend, rt9471_resume);

static const struct of_device_id rt9471_of_match[] = {
	{ .compatible = "richtek,rt9470" },
	{ .compatible = "richtek,rt9471" },
	{ .compatible = "richtek,swchg" },
	{}
};
MODULE_DEVICE_TABLE(of, rt9471_of_match);

static const struct i2c_device_id rt9471_ids[] = {
	{ "rt9470" },
	{ "rt9471" },
	{}
};
MODULE_DEVICE_TABLE(i2c, rt9471_ids);

static struct i2c_driver rt9471_driver = {
	.driver = {
		.name = "rt9471",
		.of_match_table = rt9471_of_match,
		.pm = pm_sleep_ptr(&rt9471_pm_ops),
		.dev_groups = rt9471_groups,
	},
	.probe = rt9471_probe,
	.remove = rt9471_remove,
	.shutdown = rt9471_shutdown,
	.id_table = rt9471_ids,
};
module_i2c_driver(rt9471_driver);

MODULE_AUTHOR("ShuFanLee <shufan_lee@richtek.com>");
MODULE_DESCRIPTION("X6833B RT9471 primary charger and Transsion operations");
MODULE_LICENSE("GPL");
