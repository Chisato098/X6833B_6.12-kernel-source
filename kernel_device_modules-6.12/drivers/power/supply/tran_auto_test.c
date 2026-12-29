// SPDX-License-Identifier: GPL-2.0-only
/* X6833B's 52-field factory interface, using real typed 6.12 suppliers. */
#include <linux/atomic.h>
#include <linux/capability.h>
#include <linux/device.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/slab.h>
#include <linux/sysfs.h>
#include "adapter_class.h"
#include "charger_class.h"
#include "tran_auto_test.h"
#include "tran_chg.h"

static const char *const field_names[TRAN_TEST_FIELDS] = {
	"vbus", "ibus", "vbat_cp", "vbat_gauge", "ibat", "vta_setting", "ita_setting",
	"vta_measure", "ita_measure", "bat_temp", "pcb_temp", "sw_temp", "cp_temp", "usb_temp",
	"ta_temp", "machine_temp", "ambient_temp", "pa_temp", "chg_type", "chg_status", "soc",
	"r_cable", "game_mode", "cv", "iterm", "mivr", "ilmt", "cc1_status", "cc2_status",
	"func_import", "alg_running_vol", "capacity", "real_soc", "ta_power", "chg_speed",
	"v_soc", "c_soc", "do_c", "do_v", "ui_soc", "aging", "c_car", "bat_cycle", "qmax",
	"rm_capacity", "battery_id", "old_car", "fix_chg_type", "stop_chg", "quick_chg_back",
	"irq_test", "run_path"
};
struct factory_attribute { struct device_attribute attr; unsigned int field; };
struct tran_factory {
	struct device *dev;
	struct power_supply *battery, *charger, *psy;
	struct charger_device *primary;
	struct adapter_device *pd;
	struct notifier_block pd_notifier;
	struct factory_attribute attrs[TRAN_TEST_FIELDS];
	struct attribute *attr_ptrs[TRAN_TEST_FIELDS + 1];
	struct attribute_group group;
	atomic_t pd_attached;
	u32 limit;
	int path;
	bool ready, stopping;
};
static DEFINE_MUTEX(factory_lock);
static struct tran_factory *factory;
int tran_fix_chg_type, tran_stop_charging, tran_quick_chg_back;
EXPORT_SYMBOL(tran_fix_chg_type);
EXPORT_SYMBOL(tran_stop_charging);
EXPORT_SYMBOL(tran_quick_chg_back);

int tran_factory_read(struct tran_factory_state *state)
{
	int ret = 0;
	if (!state) return -EINVAL;
	mutex_lock(&factory_lock);
	if (!factory || !factory->ready || factory->stopping) ret = -ENODEV;
	else *state = (struct tran_factory_state) { .fixed_type = READ_ONCE(tran_fix_chg_type),
		.stop = !!READ_ONCE(tran_stop_charging), .quick_back = !!READ_ONCE(tran_quick_chg_back),
		.run_path = factory->path, .pd_attached = !!atomic_read(&factory->pd_attached) };
	mutex_unlock(&factory_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(tran_factory_read);

/* factory_lock is held. A sysfs file must never redirect a command to a
 * different singleton after withdrawal/reprobe.
 */
static int set_property(struct tran_factory *f, unsigned int field, int value)
{
	int ret = 0;
	if (field >= TRAN_TEST_FIELDS) return -EINVAL;
	if (f != factory || !f->ready || f->stopping) return -ENODEV;
	switch (field) {
	case TRAN_TEST_FIX_TYPE:
		if (value < 0 || value > 12) ret = -ERANGE;
		else WRITE_ONCE(tran_fix_chg_type, value);
		break;
	case TRAN_TEST_STOP:
		if (value != 0 && value != 1) { ret = -ERANGE; break; }
		ret = tran_charge_set_factory_limit(f->limit, value);
		if (!ret) WRITE_ONCE(tran_stop_charging, value);
		break;
	case TRAN_TEST_QUICK_BACK:
		if (value != 0 && value != 1) ret = -ERANGE;
		else WRITE_ONCE(tran_quick_chg_back, value);
		break;
	case TRAN_TEST_RUN_PATH:
		if (value < 0 || value > 6) ret = -ERANGE;
		else f->path = value;
		break;
	case 26: /* actual input-current limit, uA; never a vendor PSY ID */
		if (value < 0) { ret = -ERANGE; break; }
		ret = tran_charge_set_factory_limit(value, !!READ_ONCE(tran_stop_charging));
		if (!ret) f->limit = value;
		break;
	default: ret = -EOPNOTSUPP; break;
	}
	return ret;
}

int tran_auto_test_set_property(unsigned int field, int value)
{
	int ret;

	mutex_lock(&factory_lock);
	ret = factory ? set_property(factory, field, value) : -ENODEV;
	mutex_unlock(&factory_lock);
	return ret;
}
EXPORT_SYMBOL(tran_auto_test_set_property);

static int battery_property(struct tran_factory *f, enum power_supply_property prop, int *out)
{
	union power_supply_propval value;
	int ret = power_supply_get_property(f->battery, prop, &value);
	if (!ret) *out = value.intval;
	return ret > 0 ? -EIO : ret;
}

static int get_field(struct tran_factory *f, unsigned int field, int *out)
{
	struct tran_charge_state s;
	union power_supply_propval value;
	u32 voltage, ua;
	int ret;
	if (field == 47) { *out = READ_ONCE(tran_fix_chg_type); return 0; }
	if (field == 48) { *out = READ_ONCE(tran_stop_charging); return 0; }
	if (field == 49) { *out = READ_ONCE(tran_quick_chg_back); return 0; }
	if (field == 51) { *out = f->path; return 0; }
	if (field == 19) {
		ret = power_supply_get_property(f->battery, POWER_SUPPLY_PROP_STATUS, &value);
		if (!ret) *out = value.intval;
		return ret > 0 ? -EIO : ret;
	}
	if (field == 23 || field == 25 || field == 26) {
		if (field == 23) ret = charger_dev_get_constant_voltage(f->primary, &ua);
		else if (field == 25) ret = charger_dev_get_mivr(f->primary, &ua);
		else ret = charger_dev_get_input_current(f->primary, &ua);
		if (!ret && ua > INT_MAX) ret = -ERANGE;
		if (!ret) *out = ua;
		return ret > 0 ? -EIO : ret;
	}
	if (field == 0) {
		ret = charger_dev_get_vbus(f->primary, &voltage);
		if (!ret && voltage > INT_MAX) ret = -ERANGE;
		if (!ret) *out = voltage;
		return ret > 0 ? -EIO : ret;
	}
	if (field == 42) return battery_property(f, POWER_SUPPLY_PROP_CYCLE_COUNT, out);
	if (field == 31) return battery_property(f, POWER_SUPPLY_PROP_CHARGE_FULL, out);
	if (field == 44) return battery_property(f, POWER_SUPPLY_PROP_CHARGE_NOW, out);
	ret = tran_charge_read_state(&s);
	if (ret) return ret;
	switch (field) {
	case 3: *out = s.voltage_uv; break;
	case 4: *out = s.current_ua; break;
	case 9: *out = s.temperature; break;
	case 10: *out = s.pcb_temperature; break;
	case 18:
		ret = power_supply_get_property(f->charger, POWER_SUPPLY_PROP_USB_TYPE, &value);
		if (!ret) *out = value.intval;
		break;
	case 20: case 39: *out = s.soc; break;
	case 40: *out = READ_ONCE(tran_is_aging_mode); break;
	case 41: *out = s.fg; break;
	case 43: *out = s.qmax; break;
	default: ret = -EOPNOTSUPP; break;
	}
	return ret > 0 ? -EIO : ret;
}

static ssize_t field_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct factory_attribute *field = container_of(attr, struct factory_attribute, attr);
	struct tran_factory *f = dev_get_drvdata(dev);
	int value, ret;
	mutex_lock(&factory_lock);
	ret = f->stopping || !f->ready ? -ESHUTDOWN : get_field(f, field->field, &value);
	mutex_unlock(&factory_lock);
	return ret ?: sysfs_emit(buf, "%d\n", value);
}
static ssize_t field_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count)
{
	struct factory_attribute *field = container_of(attr, struct factory_attribute, attr);
	struct tran_factory *f = dev_get_drvdata(dev);
	int value, ret;
	if (!capable(CAP_SYS_ADMIN)) return -EPERM;
	ret = kstrtoint(buf, 10, &value);
	if (!ret) {
		mutex_lock(&factory_lock);
		ret = set_property(f, field->field, value);
		mutex_unlock(&factory_lock);
	}
	return ret ?: count;
}

static int pd_notify(struct notifier_block *nb, unsigned long event, void *data)
{
	struct tran_factory *f = container_of(nb, struct tran_factory, pd_notifier);
	if (event == TA_ATTACH) atomic_set(&f->pd_attached, 1);
	else if (event == TA_DETACH || event == TA_HARD_RESET) atomic_set(&f->pd_attached, 0);
	return NOTIFY_OK;
}

static enum power_supply_property test_properties[] = { POWER_SUPPLY_PROP_ONLINE, POWER_SUPPLY_PROP_STATUS };
static int test_get_property(struct power_supply *psy, enum power_supply_property prop,
			     union power_supply_propval *out)
{
	struct tran_factory *f = power_supply_get_drvdata(psy);
	int ret;

	mutex_lock(&factory_lock);
	if (f->stopping || !f->ready)
		ret = -ENODEV;
	else if (prop == POWER_SUPPLY_PROP_ONLINE)
		ret = power_supply_get_property(f->charger, prop, out);
	else if (prop == POWER_SUPPLY_PROP_STATUS)
		ret = power_supply_get_property(f->battery, prop, out);
	else
		ret = -EOPNOTSUPP;
	mutex_unlock(&factory_lock);
	return ret > 0 ? -EIO : ret;
}
static const struct power_supply_desc test_desc = { .name = "tran-auto-test", .type = POWER_SUPPLY_TYPE_UNKNOWN,
	.properties = test_properties, .num_properties = ARRAY_SIZE(test_properties), .get_property = test_get_property };
static void put_psy(void *data) { power_supply_put(data); }
static void put_chg(void *data) { put_device(&((struct charger_device *)data)->dev); }
static void put_pd(void *data) { put_device(&((struct adapter_device *)data)->dev); }

static int test_probe(struct platform_device *pdev)
{
	struct tran_factory *f;
	struct power_supply_config config = { };
	unsigned int i;
	int ret;
	if (!of_property_read_bool(pdev->dev.of_node, "transsion,experimental-port")) return -EPERM;
	f = devm_kzalloc(&pdev->dev, sizeof(*f), GFP_KERNEL);
	if (!f) return -ENOMEM;
	f->dev = &pdev->dev;
	f->battery = power_supply_get_by_name("battery");
	if (!f->battery) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(f->dev, put_psy, f->battery); if (ret) return ret;
	f->charger = power_supply_get_by_name("charger");
	if (!f->charger) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(f->dev, put_psy, f->charger); if (ret) return ret;
	f->primary = get_charger_by_name("primary_chg");
	if (!f->primary) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(f->dev, put_chg, f->primary); if (ret) return ret;
	f->pd = get_adapter_by_name("pd_adapter");
	if (!f->pd) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(f->dev, put_pd, f->pd); if (ret) return ret;
	f->pd_notifier.notifier_call = pd_notify;
	ret = register_adapter_device_notifier(f->pd, &f->pd_notifier); if (ret) return ret;
	platform_set_drvdata(pdev, f);
	/* Reserve before publishing sysfs or PSY callbacks. Neither can operate
	 * until ready is set at the end of successful probe.
	 */
	mutex_lock(&factory_lock);
	ret = factory ? -EBUSY : 0;
	if (!ret) factory = f;
	mutex_unlock(&factory_lock);
	if (ret) goto unregister;
	for (i = 0; i < TRAN_TEST_FIELDS; i++) {
		struct device_attribute *a = &f->attrs[i].attr;
		sysfs_attr_init(&a->attr);
		a->attr.name = field_names[i];
		a->attr.mode = 0440;
		a->show = field_show;
		if (i == 26 || (i >= 47 && i <= 49)) { a->attr.mode = 0640; a->store = field_store; }
		f->attrs[i].field = i;
		f->attr_ptrs[i] = &a->attr;
	}
	f->group.attrs = f->attr_ptrs;
	ret = sysfs_create_group(&pdev->dev.kobj, &f->group);
	if (ret) goto withdraw;
	config.drv_data = f;
	config.of_node = pdev->dev.of_node;
	f->psy = devm_power_supply_register(f->dev, &test_desc, &config);
	if (IS_ERR(f->psy)) { ret = PTR_ERR(f->psy); goto remove_group; }
	mutex_lock(&factory_lock);
	f->ready = true;
	mutex_unlock(&factory_lock);
	return 0;
remove_group:
	sysfs_remove_group(&pdev->dev.kobj, &f->group);
withdraw:
	mutex_lock(&factory_lock);
	f->stopping = true;
	if (factory == f) factory = NULL;
	mutex_unlock(&factory_lock);
unregister:
	unregister_adapter_device_notifier(f->pd, &f->pd_notifier);
	return ret;
}
static void test_remove(struct platform_device *pdev)
{
	struct tran_factory *f = platform_get_drvdata(pdev);
	mutex_lock(&factory_lock);
	f->stopping = true;
	f->ready = false;
	if (factory == f) factory = NULL;
	mutex_unlock(&factory_lock);
	sysfs_remove_group(&pdev->dev.kobj, &f->group);
	unregister_adapter_device_notifier(f->pd, &f->pd_notifier);
}
static const struct of_device_id test_match[] = { { .compatible = "tran,auto_test" }, { } };
MODULE_DEVICE_TABLE(of, test_match);
static struct platform_driver test_driver = { .probe = test_probe, .remove = test_remove,
	.driver = { .name = "tran_auto_test", .of_match_table = test_match } };
module_platform_driver(test_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Experimental X6833B bounded factory fields with real PSY/charger/PD data");
