// SPDX-License-Identifier: GPL-2.0-only
/* X6833B JEITA/PCB/aging policy and gauge accounting for 6.12. */
#include <linux/device.h>
#include <linux/iio/consumer.h>
#include <linux/iio/types.h>
#include <linux/jiffies.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/nvmem-consumer.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/slab.h>
#include <linux/sysfs.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>
#include "charger_class.h"
#include "charger_transsion.h"
#include "tran_chg.h"
#include "tran_battery_aging.h"
#include "tran_charge_account.h"
#include "tran_gauge_sample.h"

struct tran_charge {
	struct device *dev;
	struct charger_device *primary;
	struct power_supply *battery, *charger, *gauge;
	struct iio_channel *pcb;
	struct nvmem_cell *plug_cell;
	struct delayed_work account_work;
	struct tran_aging_source aging_source;
	u32 charge[7], input[7], cv[7];
	struct tran_pcb_curve curves[3];
	struct tran_plug_counter plugs;
	u32 max_delta, factory_limit;
	int bootmode, accounting_error;
	s64 total_fg;
	int last_fg;
	bool have_fg, stop, otg, capacity_hold, ready, stopping, controls_attempted;
};

static DEFINE_MUTEX(policy_lock);
static struct tran_charge *policy;
int g_tran_qmax, monkey_flag, tran_is_aging_mode;
EXPORT_SYMBOL(g_tran_qmax);
EXPORT_SYMBOL(monkey_flag);
EXPORT_SYMBOL(tran_is_aging_mode);

static bool gauge_supports(const struct power_supply_desc *desc,
			   enum power_supply_property prop)
{
	size_t i;

	for (i = 0; i < desc->num_properties; i++)
		if (desc->properties[i] == prop)
			return true;
	return false;
}

static int psy_value(struct power_supply *psy, enum power_supply_property prop, int *value)
{
	union power_supply_propval result;
	int ret = power_supply_get_property(psy, prop, &result);

	if (ret)
		return ret < 0 ? ret : -EIO;
	*value = result.intval;
	return 0;
}

/* Called under policy_lock, including by the aging callback. Never call the
 * aging interface while holding this lock (its source callback takes it).
 */
static int read_state(struct tran_charge *p, struct tran_charge_state *out)
{
	struct tran_charge_state s = { 0 };
	int temp, full, online, usb, pcb, ret;

	if (!p->ready || p->stopping)
		return -ESHUTDOWN;
	ret = psy_value(p->battery, POWER_SUPPLY_PROP_CAPACITY, &s.soc);
	if (!ret) ret = psy_value(p->battery, POWER_SUPPLY_PROP_TEMP, &temp);
	if (!ret) ret = psy_value(p->battery, POWER_SUPPLY_PROP_VOLTAGE_NOW, &s.voltage_uv);
	if (!ret) ret = psy_value(p->battery, POWER_SUPPLY_PROP_CURRENT_NOW, &s.current_ua);
	if (!ret) ret = psy_value(p->gauge, POWER_SUPPLY_PROP_CHARGE_COUNTER, &s.fg);
	if (!ret) ret = psy_value(p->gauge, POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN, &full);
	if (!ret) ret = psy_value(p->charger, POWER_SUPPLY_PROP_ONLINE, &online);
	if (!ret) ret = psy_value(p->charger, POWER_SUPPLY_PROP_USB_TYPE, &usb);
	if (!ret) {
		ret = iio_read_channel_processed(p->pcb, &pcb);
		/* IIO processed providers may return positive IIO_VAL_INT, unlike
		 * PSY/charger callbacks. A nonnegative result is valid here.
		 */
		if (ret >= 0) ret = 0;
	}
	if (ret)
		return ret < 0 ? ret : -EIO;
	if (s.soc < 0 || s.soc > 100 || temp < -600 || temp > 1200 ||
	    s.voltage_uv <= 0 || online < 0 || online > 1 || pcb < -60000 || pcb > 160000)
		return -ERANGE;
	s.temperature = temp / 10;
	s.temperature_decicelsius = temp;
	s.pcb_temperature = pcb / 1000;
	ret = tran_gauge_units(full, s.fg, &s.qmax, &s.fg);
	if (ret)
		return ret;
	s.online = !!online;
	s.dcp = usb == POWER_SUPPLY_USB_TYPE_DCP;
	s.otg_active = p->otg;
	if (p->accounting_error || p->plugs.pending)
		return p->accounting_error ?: -EAGAIN;
	s.plug_times = p->plugs.committed;
	WRITE_ONCE(g_tran_qmax, s.qmax);
	*out = s;
	return 0;
}

int tran_charge_read_state(struct tran_charge_state *state)
{
	int ret;

	if (!state)
		return -EINVAL;
	mutex_lock(&policy_lock);
	ret = policy ? read_state(policy, state) : -ENODEV;
	mutex_unlock(&policy_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(tran_charge_read_state);

int tran_charge_set_factory_limit(u32 ua, bool stop)
{
	int ret = 0;

	if (ua > INT_MAX)
		return -ERANGE;
	mutex_lock(&policy_lock);
	if (!policy || !policy->ready || policy->stopping)
		ret = -ENODEV;
	else {
		policy->factory_limit = ua;
		policy->stop = stop;
		if (stop) {
			int hzret;

			policy->controls_attempted = true;
			ret = charger_dev_enable(policy->primary, false);
			hzret = charger_dev_enable_hz(policy->primary, true);
			ret = ret ?: hzret;
		} else if (ua) {
			u32 present;

			ret = charger_dev_get_input_current(policy->primary, &present);
			if (!ret && ua < present) {
				policy->controls_attempted = true;
				ret = charger_dev_set_input_current(policy->primary, ua);
			}
		}
		if (ret > 0)
			ret = -EIO;
		/* Removing a factory stop never enables charging. The actual policy
		 * owner must revalidate its full safety state before doing so.
		 */
	}
	mutex_unlock(&policy_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(tran_charge_set_factory_limit);

int tran_charge_set_otg_active(bool active)
{
	int ret = 0;

	mutex_lock(&policy_lock);
	if (!policy || !policy->ready || policy->stopping)
		ret = -ENODEV;
	else {
		policy->otg = active;
		if (active) {
			int hzret;

			policy->controls_attempted = true;
			ret = charger_dev_enable(policy->primary, false);
			hzret = charger_dev_enable_hz(policy->primary, true);
			ret = ret ?: hzret;
			if (ret > 0) ret = -EIO;
		}
	}
	mutex_unlock(&policy_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(tran_charge_set_otg_active);

int set_jeita_charging_current(const struct tran_charge_request *r, struct tran_charge_limits *out)
{
	struct tran_charge_limits result;
	struct tran_charge *p;
	int ret = 0;

	if (!r || !out || r->jeita_band >= 7 || r->family >= 3 ||
	    r->pcb_temperature < -60 || r->pcb_temperature > 160)
		return -EINVAL;
	mutex_lock(&policy_lock);
	p = policy;
	if (!p || !p->ready || p->stopping) { ret = -ENODEV; goto done; }
	result.input_ua = min(r->input_ua, p->input[r->jeita_band]);
	result.charge_ua = min(r->charge_ua, p->charge[r->jeita_band]);
	result.cv_uv = min(r->cv_uv, p->cv[r->jeita_band]);
	result.charge_ua = tran_pcb_limit(&p->curves[r->family], r->pcb_temperature,
					result.charge_ua, &p->max_delta);
	if (r->bypass_limit_ua)
		result.charge_ua = min(result.charge_ua, r->bypass_limit_ua);
	if (p->factory_limit) {
		result.charge_ua = min(result.charge_ua, p->factory_limit);
		result.input_ua = min(result.input_ua, p->factory_limit);
	}
	result.enable = !p->stop && !p->otg && result.input_ua && result.charge_ua &&
		result.cv_uv && r->jeita_band && r->jeita_band < 6;
	if (!result.enable)
		result.charge_ua = 0;
	*out = result;
done:
	mutex_unlock(&policy_lock);
	return ret;
}
EXPORT_SYMBOL(set_jeita_charging_current);

int tran_ctl_aging_capacity(struct charger_device *charger, bool enable)
{
	struct tran_charge_state s;
	struct tran_charge *p;
	int ret, hzret, mode;
	bool permitted;

	mutex_lock(&policy_lock);
	p = policy;
	if (!p || !p->ready || p->stopping || charger != p->primary) { ret = -ENODEV; goto done; }
	p->controls_attempted = true;
	ret = read_state(p, &s);
	if (ret) {
		/* Sensor/provider failure is not permission to keep charging. */
		charger_dev_enable(charger, false);
		charger_dev_enable_hz(charger, true);
		goto done;
	}
	mode = READ_ONCE(monkey_flag);
	if (mode == 2 || READ_ONCE(tran_is_aging_mode)) {
		if (s.soc >= 75) p->capacity_hold = true;
		else if (s.soc <= 70) p->capacity_hold = false;
	} else if (mode == 4) {
		if (s.soc >= 70) p->capacity_hold = true;
		else if (s.soc <= 40) p->capacity_hold = false;
	} else {
		p->capacity_hold = false;
	}
	/* Factory mode6 never overrides the real caller's safety refusal. */
	permitted = enable && !p->capacity_hold && mode != 5 && !p->stop && !p->otg &&
		s.online && s.temperature_decicelsius >= 0 && s.temperature_decicelsius < 500;
	if (!permitted) {
		ret = charger_dev_enable(charger, false);
		hzret = charger_dev_enable_hz(charger, true);
	} else {
		ret = charger_dev_enable_hz(charger, false);
		hzret = ret ? charger_dev_enable(charger, false) : charger_dev_enable(charger, true);
	}
	ret = ret ?: hzret;
	if (ret) {
		charger_dev_enable(charger, false);
		charger_dev_enable_hz(charger, true);
	}
	if (ret > 0) ret = -EIO;
done:
	mutex_unlock(&policy_lock);
	return ret;
}
EXPORT_SYMBOL(tran_ctl_aging_capacity);

int tran_chg_get_bootmode(void)
{
	int mode;
	mutex_lock(&policy_lock);
	mode = policy && policy->ready ? policy->bootmode : -ENODEV;
	mutex_unlock(&policy_lock);
	return mode;
}
EXPORT_SYMBOL(tran_chg_get_bootmode);

int aging_mode_setup(void)
{
	struct device_node *chosen;
	const char *bootargs;
	bool enabled = false;
	int bytes, ret = 0;

	chosen = of_find_node_by_path("/chosen");
	if (chosen) {
		bootargs = of_get_property(chosen, "bootargs", &bytes);
		if (bootargs)
			ret = tran_parse_aging_bootargs(bootargs, bytes, &enabled);
		of_node_put(chosen);
	}
	if (!ret) WRITE_ONCE(tran_is_aging_mode, enabled);
	return ret;
}
EXPORT_SYMBOL(aging_mode_setup);

void saletool_fg_accumulative(int fg)
{
	s64 delta;
	mutex_lock(&policy_lock);
	if (policy && policy->ready && !policy->stopping) {
		delta = (s64)policy->last_fg - fg;
		if (policy->have_fg && delta > 0)
			policy->total_fg = min_t(s64, policy->total_fg + delta, INT_MAX);
		policy->last_fg = fg;
		policy->have_fg = true;
	}
	mutex_unlock(&policy_lock);
}
EXPORT_SYMBOL(saletool_fg_accumulative);

int saletoll_get_addtion_time(void)
{
	int time;
	mutex_lock(&policy_lock);
	if (!policy || !policy->ready || policy->stopping)
		time = -ENODEV;
	else if (policy->accounting_error || policy->plugs.pending)
		time = policy->accounting_error ?: -EAGAIN;
	else
		time = policy->plugs.committed;
	mutex_unlock(&policy_lock);
	return time;
}
EXPORT_SYMBOL(saletoll_get_addtion_time);

static int aging_snapshot(void *data, struct tran_aging_snapshot *out)
{
	struct tran_charge *p = data;
	struct tran_charge_state s;
	int ret;
	mutex_lock(&policy_lock);
	ret = read_state(p, &s);
	if (!ret) *out = (struct tran_aging_snapshot) { .qmax = s.qmax,
		.plug_times = s.plug_times, .charger_type = s.online ? 1 : 0 };
	mutex_unlock(&policy_lock);
	return ret;
}

static int read_plug_count(void *data, unsigned int *count)
{
	struct tran_charge *p = data;
	void *raw;
	size_t size;
	u32 value;

	raw = nvmem_cell_read(p->plug_cell, &size);
	if (IS_ERR(raw))
		return PTR_ERR(raw);
	if (size != sizeof(__le32)) {
		kfree(raw);
		return -EINVAL;
	}
	value = get_unaligned_le32(raw);
	kfree(raw);
	if (value > INT_MAX)
		return -ERANGE;
	*count = value;
	return 0;
}

static int write_plug_count(void *data, unsigned int count)
{
	struct tran_charge *p = data;
	__le32 raw = cpu_to_le32(count);

	return nvmem_cell_write(p->plug_cell, &raw, sizeof(raw));
}

static void account_work(struct work_struct *work)
{
	struct tran_charge *p = container_of(to_delayed_work(work), struct tran_charge, account_work);
	struct tran_charge_state s;
	const struct tran_plug_store store = {
		.data = p, .read = read_plug_count, .write = write_plug_count,
	};
	bool valid = false;
	int ret, online;

	mutex_lock(&policy_lock);
	if (!p->stopping) {
		ret = psy_value(p->charger, POWER_SUPPLY_PROP_ONLINE, &online);
		if (!ret && (online < 0 || online > 1))
			ret = -ERANGE;
		if (!ret) {
			ret = tran_plug_account(&p->plugs, online, &store);
			if (!online)
				p->max_delta = 0;
		}
		p->accounting_error = ret;
		valid = !ret && !read_state(p, &s);
	}
	mutex_unlock(&policy_lock);
	if (valid) {
		saletool_fg_accumulative(s.fg);
		battery_fg_aging(s.temperature, s.soc, s.fg);
	}
	if (!READ_ONCE(p->stopping))
		queue_delayed_work(system_freezable_wq, &p->account_work, msecs_to_jiffies(10000));
}

static ssize_t policy_state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct tran_charge *p = dev_get_drvdata(dev);
	struct tran_charge_state s;
	int ret;

	mutex_lock(&policy_lock);
	ret = read_state(p, &s);
	mutex_unlock(&policy_lock);
	return ret ?: sysfs_emit(buf, "soc=%d temp=%d pcb=%d qmax=%d fg=%d plugs=%d online=%u otg=%u\n",
		s.soc, s.temperature, s.pcb_temperature, s.qmax, s.fg, s.plug_times, s.online, s.otg_active);
}
static DEVICE_ATTR_RO(policy_state);
static ssize_t gauge_field_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct tran_charge *p = dev_get_drvdata(dev);
	bool full = !strcmp(attr->attr.name, "BATTERY_QMAX");
	int ret, value;

	mutex_lock(&policy_lock);
	ret = !p->ready || p->stopping ? -ESHUTDOWN :
		psy_value(p->gauge, full ? POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN :
			  POWER_SUPPLY_PROP_CHARGE_COUNTER, &value);
	mutex_unlock(&policy_lock);
	if (ret)
		return ret;
	if (full ? (value < 2000 || value % 1000) : value % 100)
		return -ERANGE;
	return sysfs_emit(buf, "%d\n", value / (full ? 1000 : 100));
}
static DEVICE_ATTR(BATTERY_QMAX, 0444, gauge_field_show, NULL);
static DEVICE_ATTR(fg_coulomb, 0444, gauge_field_show, NULL);
static struct attribute *policy_attrs[] = {
	&dev_attr_policy_state.attr, &dev_attr_BATTERY_QMAX.attr,
	&dev_attr_fg_coulomb.attr, NULL,
};
ATTRIBUTE_GROUPS(policy);

static void put_supply(void *data) { power_supply_put(data); }
static void put_primary(void *data) { put_device(&((struct charger_device *)data)->dev); }

static void charge_stop(void *data)
{
	struct tran_charge *p = data;

	mutex_lock(&policy_lock);
	p->stopping = true;
	p->ready = false;
	if (policy == p) {
		policy = NULL;
		WRITE_ONCE(g_tran_qmax, 0);
	}
	if (p->controls_attempted) {
		int ret = charger_dev_enable(p->primary, false);
		int hzret = charger_dev_enable_hz(p->primary, true);

		if (ret || hzret)
			dev_err(p->dev, "charger shutdown failed: enable=%d hz=%d\n", ret, hzret);
	}
	mutex_unlock(&policy_lock);
	cancel_delayed_work_sync(&p->account_work);
	tran_aging_unregister_source(&p->aging_source);
}

static int charge_probe(struct platform_device *pdev)
{
	static const char *const bands[] = { "below_neg10", "below_t0", "t0_to_t1", "t1_to_t2",
		"t2_to_t3", "t3_to_t4", "above_t4" };
	static const char *const prefixes[] = { "", "kom_", "wireless_" };
	static const char *const properties[] = { "pcb_temp_step_one", "pcb_cur_step_one",
		"pcb_temp_step_two", "pcb_cur_step_two", "pcb_min_chg_cur" };
	struct device_node *node = pdev->dev.of_node;
	struct tran_charge *p;
	char property[80];
	enum iio_chan_type pcb_type;
	u32 bootmode;
	unsigned int i, j;
	int ret;

	if (!of_property_read_bool(node, "transsion,experimental-port")) return -EPERM;
	ret = aging_mode_setup();
	if (ret) return ret;
	p = devm_kzalloc(&pdev->dev, sizeof(*p), GFP_KERNEL);
	if (!p) return -ENOMEM;
	p->dev = &pdev->dev;
	for (i = 0; i < 7; i++) {
		snprintf(property, sizeof(property), "jeita_%s_chg_cur", bands[i]);
		ret = of_property_read_u32(node, property, &p->charge[i]);
		if (ret) return ret;
		snprintf(property, sizeof(property), "jeita_%s_input_cur", bands[i]);
		ret = of_property_read_u32(node, property, &p->input[i]);
		if (ret) return ret;
		snprintf(property, sizeof(property), "jeita_%s_topoff_voltage", bands[i]);
		ret = of_property_read_u32(node, property, &p->cv[i]);
		if (ret || p->charge[i] > INT_MAX || p->input[i] > INT_MAX || p->cv[i] > INT_MAX)
			return ret ?: -ERANGE;
	}
	for (i = 0; i < 3; i++) {
		u32 values[5];
		for (j = 0; j < 5; j++) {
			snprintf(property, sizeof(property), "%s%s", prefixes[i], properties[j]);
			ret = of_property_read_u32(node, property, &values[j]);
			if (ret || values[j] > INT_MAX) return ret ?: -ERANGE;
		}
		if (values[0] >= values[2] || values[2] > 160) return -ERANGE;
		p->curves[i] = (struct tran_pcb_curve) { values[0], values[1], values[2], values[3], values[4] };
	}
	/* An IIO consumer reference survives supplier withdrawal; the old thermal
	 * name lookup returned a raw, unowned zone pointer. IIO_TEMP processed data
	 * is milli-Celsius, never a guessed ADC-to-temperature calibration.
	 */
	p->pcb = devm_iio_channel_get(&pdev->dev, "pcb-temp");
	if (IS_ERR(p->pcb)) return PTR_ERR(p->pcb);
	ret = iio_get_channel_type(p->pcb, &pcb_type);
	if (ret || pcb_type != IIO_TEMP) return ret ?: -EINVAL;
	p->primary = get_charger_by_name("primary_chg");
	if (!p->primary) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(&pdev->dev, put_primary, p->primary);
	if (ret) return ret;
	p->gauge = power_supply_get_by_name("mtk-gauge");
	if (!p->gauge)
		return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(&pdev->dev, put_supply, p->gauge);
	if (ret)
		return ret;
	if (!gauge_supports(p->gauge->desc, POWER_SUPPLY_PROP_CHARGE_COUNTER) ||
	    !gauge_supports(p->gauge->desc, POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN))
		return -EOPNOTSUPP;
	p->battery = power_supply_get_by_name("battery");
	if (!p->battery) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(&pdev->dev, put_supply, p->battery);
	if (ret) return ret;
	p->charger = power_supply_get_by_name("charger");
	if (!p->charger) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(&pdev->dev, put_supply, p->charger);
	if (ret) return ret;
	p->plug_cell = devm_nvmem_cell_get(&pdev->dev, "plug-times");
	if (IS_ERR(p->plug_cell)) return PTR_ERR(p->plug_cell);
	ret = read_plug_count(p, &p->plugs.committed);
	if (ret) return ret;
	p->plugs.target = p->plugs.committed;
	ret = of_property_read_u32(node, "transsion,bootmode", &bootmode);
	if (ret || bootmode > INT_MAX) return ret ?: -ERANGE;
	p->bootmode = bootmode;
	INIT_DELAYED_WORK(&p->account_work, account_work);
	p->aging_source = (struct tran_aging_source) { .dev = &pdev->dev, .owner = THIS_MODULE,
		.data = p, .snapshot = aging_snapshot };
	mutex_lock(&policy_lock);
	ret = policy ? -EBUSY : 0;
	if (!ret) policy = p;
	mutex_unlock(&policy_lock);
	if (ret) return ret;
	ret = tran_aging_register_source(&p->aging_source);
	if (ret) {
		mutex_lock(&policy_lock); policy = NULL; mutex_unlock(&policy_lock);
		return ret;
	}
	platform_set_drvdata(pdev, p);
	/* Also unwind a failure in driver-core group publication after probe,
	 * before devres releases any of the suppliers used by the worker.
	 */
	ret = devm_add_action_or_reset(&pdev->dev, charge_stop, p);
	if (ret) return ret;
	mutex_lock(&policy_lock);
	p->ready = true;
	mutex_unlock(&policy_lock);
	queue_delayed_work(system_freezable_wq, &p->account_work, 0);
	return 0;
}

static void charge_remove(struct platform_device *pdev)
{
	struct tran_charge *p = platform_get_drvdata(pdev);

	devm_remove_action(&pdev->dev, charge_stop, p);
	charge_stop(p);
}
static const struct of_device_id charge_match[] = {
	{ .compatible = "transsion,x6833b-charge-policy" },
	{ .compatible = "tran,chg_fun" }, { },
};
MODULE_DEVICE_TABLE(of, charge_match);
static struct platform_driver charge_driver = { .probe = charge_probe, .remove = charge_remove,
	.driver = { .name = "tran_chg", .of_match_table = charge_match, .dev_groups = policy_groups } };
module_platform_driver(charge_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Experimental X6833B JEITA/PCB/aging policy with real gauge accounting");
