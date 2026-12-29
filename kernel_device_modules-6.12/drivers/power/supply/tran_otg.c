// SPDX-License-Identifier: GPL-2.0-only
/* X6833B OTG boost/protection, using owned 6.12 suppliers, not 5.10 offsets. */
#include <linux/atomic.h>
#include <linux/capability.h>
#include <linux/compat.h>
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/iio/consumer.h>
#include <linux/iio/types.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/power_supply.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/usb/role.h>
#include <linux/workqueue.h>
#include "adapter_class.h"
#include "charger_class.h"
#include "charger_transsion.h"
#include "tran_chg.h"
#include "tran_otg.h"
#include "tran_usb_owner.h"

struct otg_pins { struct pinctrl_state *low, *high; };
struct tran_otg {
	struct device *dev;
	struct charger_device *primary, *secondary;
	struct adapter_device *pd;
	struct power_supply *battery, *charger;
	struct usb_role_switch *role;
	struct iio_channel *emark;
	struct pinctrl *pins;
	struct otg_pins power, meta;
	struct delayed_work monitor;
	struct notifier_block charger_nb, pd_nb;
	struct miscdevice misc;
	struct tran_usb_lease lease;
	atomic_t fault;
	u64 generation;
	u32 normal_ua, warm_ua, boost_uv, min_battery_uv, max_vbus_uv, period_ms;
	int stop_temp, warm_temp, hysteresis, mode, last_error;
	bool plugged, hot, warm, uncertain, ready, stopping, suspended;
};

/* All exported/control/monitor supplier operations are sleepable and serialized.
 * Atomic notifier callbacks only latch a fault and enqueue the same worker.
 */
static DEFINE_MUTEX(otg_lock);
static struct tran_otg *otg;
static u64 otg_generation;

static int status(int ret) { return ret > 0 ? -EIO : ret; }
static void first_error(int *first, int ret) { if (!*first) *first = status(ret); }

static int select_power(struct tran_otg *o, bool on)
{
	return status(pinctrl_select_state(o->pins, on ? o->power.high : o->power.low));
}

static int stop_locked(struct tran_otg *o)
{
	int ret = 0;
	if (!o->mode && !o->uncertain && !o->lease.generation) return 0;

	/* A failed enable may already have asserted an output. Attempt every off
	 * operation; never clear the charging exclusion after an uncertain stop.
	 */
	first_error(&ret, charger_dev_enable_otg(o->primary, false));
	if (o->secondary)
		first_error(&ret, charger_dev_enable_otg(o->secondary, false));
	first_error(&ret, select_power(o, false));
	first_error(&ret, charger_dev_set_pfm_mode(o->primary, false));
	if (o->lease.generation) first_error(&ret, tran_usb_release(&o->lease));
	if (!ret) {
		o->mode = 0;
		o->uncertain = false;
		first_error(&ret, tran_charge_set_otg_active(false));
	} else {
		o->uncertain = true;
	}
	if (ret)
		o->last_error = ret;
	return ret;
}

static int measurement(struct power_supply *psy, enum power_supply_property prop, int *out)
{
	union power_supply_propval v;
	int ret = status(power_supply_get_property(psy, prop, &v));
	if (!ret) *out = v.intval;
	return ret;
}

static int temperature_locked(struct tran_otg *o, int *temperature)
{
	int temp, ret = measurement(o->battery, POWER_SUPPLY_PROP_TEMP, &temp);
	if (ret) return ret;
	if (temp < -600 || temp > 1200) return -ERANGE;
	/* Compare in tenths of a degree: truncation must not admit a boundary. */
	if (temp >= o->stop_temp * 10) o->hot = true;
	else if (temp <= (o->stop_temp - o->hysteresis) * 10) o->hot = false;
	if (temp >= o->warm_temp * 10) o->warm = true;
	else if (temp <= (o->warm_temp - o->hysteresis) * 10) o->warm = false;
	*temperature = temp;
	return 0;
}

static int eligible_locked(struct tran_otg *o)
{
	int temp, voltage, online, ret;
	if (!o->ready || o->stopping || o->suspended) return -ESHUTDOWN;
	if (!o->plugged || usb_role_switch_get_role(o->role) != USB_ROLE_HOST)
		return -ENOTCONN;
	ret = temperature_locked(o, &temp);
	if (!ret) ret = measurement(o->battery, POWER_SUPPLY_PROP_VOLTAGE_NOW, &voltage);
	if (!ret) ret = measurement(o->charger, POWER_SUPPLY_PROP_ONLINE, &online);
	if (ret) return ret;
	if (online != 0 || voltage < o->min_battery_uv || voltage > 5000000 ||
	    temp < 0 || o->hot) return -EPERM;
	return 0;
}

static int enable_locked(struct tran_otg *o, int mode)
{
	int ret;
	if (mode < 0 || mode > 2) return -EINVAL;
	if (!mode) return stop_locked(o);
	ret = eligible_locked(o);
	if (ret) {
		if (o->mode || o->uncertain) stop_locked(o);
		return ret;
	}
	if (o->uncertain || atomic_read(&o->fault)) return -EIO;
	if (!o->lease.generation) {
		ret = tran_usb_claim(o->dev, TRAN_USB_OTG, o->boost_uv,
				     o->normal_ua, &o->lease);
		if (ret) return ret;
	} else {
		ret = tran_usb_check(&o->lease, o->boost_uv, o->normal_ua);
		if (ret) { stop_locked(o); return ret; }
	}
	ret = tran_charge_set_otg_active(true);
	if (ret) { tran_usb_release(&o->lease); return ret; }
	o->uncertain = true;
	ret = status(charger_dev_set_boost_current_limit(o->primary,
						 o->warm ? o->warm_ua : o->normal_ua));
	if (!ret) ret = status(charger_dev_set_boost_voltage(o->primary, o->boost_uv));
	if (!ret) ret = status(charger_dev_set_pfm_mode(o->primary, mode == 2));
	if (!ret && o->secondary) ret = status(charger_dev_enable_otg(o->secondary, true));
	if (!ret) ret = status(charger_dev_enable_otg(o->primary, true));
	if (!ret) ret = select_power(o, true);
	if (ret) {
		stop_locked(o);
		o->last_error = ret;
		return ret;
	}
	o->mode = mode;
	o->uncertain = false;
	o->last_error = 0;
	mod_delayed_work(system_wq, &o->monitor, msecs_to_jiffies(o->period_ms));
	return 0;
}

int tran_otg_enable_vbus(int mode)
{
	int ret;
	mutex_lock(&otg_lock);
	ret = otg && otg->ready && !otg->stopping ? enable_locked(otg, mode) : -ENODEV;
	mutex_unlock(&otg_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(tran_otg_enable_vbus);

int tran_set_otg_plug_in(bool plugged)
{
	int ret = 0;
	mutex_lock(&otg_lock);
	if (!otg || !otg->ready || otg->stopping) ret = -ENODEV;
	else {
		otg->plugged = plugged;
		if (!plugged) {
			cancel_delayed_work(&otg->monitor);
			ret = stop_locked(otg);
			if (!ret) atomic_set(&otg->fault, 0);
		}
	}
	mutex_unlock(&otg_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(tran_set_otg_plug_in);

#define OTG_GETTER(name, expression) \
int name(void) \
{ \
	int ret; \
	mutex_lock(&otg_lock); \
	ret = otg && otg->ready && !otg->stopping ? (expression) : -ENODEV; \
	mutex_unlock(&otg_lock); \
	return ret; \
}
OTG_GETTER(tran_get_otg_plug_in, otg->plugged)
OTG_GETTER(tran_get_otg_hight_temp_flag, otg->hot)
OTG_GETTER(tran_get_otg_enable, otg->uncertain ? -EIO : otg->mode)
EXPORT_SYMBOL_GPL(tran_get_otg_plug_in);
EXPORT_SYMBOL_GPL(tran_get_otg_hight_temp_flag);
EXPORT_SYMBOL_GPL(tran_get_otg_enable);

int emark_line_check(void)
{
	int samples[4], low, high, selected, i, ret = -ENODEV;
	s64 sum = 0;
	mutex_lock(&otg_lock);
	if (!otg || !otg->ready || otg->stopping) goto out;
	for (i = 0; i < 4; i++) {
		ret = iio_read_channel_processed(otg->emark, &samples[i]);
		if (ret < 0) goto out;
		if (samples[i] < 0 || samples[i] > 5000) { ret = -ERANGE; goto out; }
		if (i != 3) msleep(20);
	}
	low = high = samples[0];
	for (i = 1; i < 4; i++) {
		low = min(low, samples[i]); high = max(high, samples[i]);
		sum += samples[i];
	}
	/* Stock's four-sample direction/extremum classifier, without ignored IIO
	 * errors or stale samples. IIO_VOLTAGE processed units are millivolts.
	 */
	selected = sum / 3 > samples[0] ? high : low;
	ret = selected < 180 || selected > 400;
out:
	mutex_unlock(&otg_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(emark_line_check);

static void monitor_work(struct work_struct *work)
{
	struct tran_otg *o = container_of(to_delayed_work(work), struct tran_otg, monitor);
	u32 vbus = 0;
	int ret;
	mutex_lock(&otg_lock);
	if (!o->ready || o->stopping || o->suspended || (!o->mode && !o->uncertain)) goto out;
	ret = atomic_read(&o->fault) ? -EIO : eligible_locked(o);
	if (!ret) ret = tran_usb_check(&o->lease, o->boost_uv, o->normal_ua);
	if (!ret) ret = status(charger_dev_kick_wdt(o->primary));
	if (!ret) ret = status(charger_dev_get_vbus(o->primary, &vbus));
	if (!ret && (vbus < 2500000 || vbus > o->max_vbus_uv)) ret = -ERANGE;
	if (!ret) ret = status(charger_dev_set_boost_current_limit(o->primary,
						 o->warm ? o->warm_ua : o->normal_ua));
	if (ret) {
		/* Never continue from a bad/stale measurement. Latch until a genuine
		 * unplug plus successful off, rather than automatically repowering.
		 */
		atomic_set(&o->fault, 1);
		stop_locked(o);
		o->last_error = ret;
	} else {
		mod_delayed_work(system_wq, &o->monitor, msecs_to_jiffies(o->period_ms));
	}
out:
	mutex_unlock(&otg_lock);
}

static int charger_notify(struct notifier_block *nb, unsigned long event, void *data)
{
	struct tran_otg *o = container_of(nb, struct tran_otg, charger_nb);
	if (event == CHARGER_DEV_NOTIFY_OTG_FAULT) {
		atomic_set(&o->fault, 1);
		mod_delayed_work(system_wq, &o->monitor, 0);
	}
	return NOTIFY_OK;
}
static int pd_notify(struct notifier_block *nb, unsigned long event, void *data)
{
	struct tran_otg *o = container_of(nb, struct tran_otg, pd_nb);
	if (event == TA_DETACH || event == TA_HARD_RESET || event == MTK_TYPEC_WD_STATUS) {
		atomic_set(&o->fault, 1);
		mod_delayed_work(system_wq, &o->monitor, 0);
	}
	return NOTIFY_OK;
}

/* Open fds contain only a generation number, not devm memory. Removal/reprobe
 * cannot redirect a factory ioctl to another device or free its private data.
 */
static int factory_open(struct inode *inode, struct file *file)
{
	struct miscdevice *misc = file->private_data;
	u64 *generation = kmalloc(sizeof(*generation), GFP_KERNEL);
	int ret = 0;
	if (!generation) return -ENOMEM;
	mutex_lock(&otg_lock);
	if (!otg || !otg->ready || &otg->misc != misc) ret = -ENODEV;
	else *generation = otg->generation;
	mutex_unlock(&otg_lock);
	if (ret) kfree(generation); else file->private_data = generation;
	return ret;
}
static int factory_release(struct inode *inode, struct file *file)
{
	kfree(file->private_data); return 0;
}
static long factory_ioctl(struct file *file, unsigned int command, unsigned long arg)
{
	int value, ret;
	if (!capable(CAP_SYS_ADMIN)) return -EPERM;
	if (command != _IOW('k', 15, int)) return -ENOTTY;
	if (copy_from_user(&value, (void __user *)arg, sizeof(value))) return -EFAULT;
	if (value != 0 && value != 1) return -EINVAL;
	mutex_lock(&otg_lock);
	if (!otg || !otg->ready || otg->generation != *(u64 *)file->private_data) ret = -ENODEV;
	else if (otg->mode || otg->uncertain) ret = -EBUSY;
	else ret = status(pinctrl_select_state(otg->pins, value ? otg->meta.high : otg->meta.low));
	mutex_unlock(&otg_lock);
	return ret;
}
#ifdef CONFIG_COMPAT
static long factory_compat_ioctl(struct file *file, unsigned int command, unsigned long arg)
{
	return factory_ioctl(file, command, (unsigned long)compat_ptr(arg));
}
#endif
static const struct file_operations factory_fops = {
	.owner = THIS_MODULE, .open = factory_open, .release = factory_release,
	.unlocked_ioctl = factory_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = factory_compat_ioctl,
#endif
	.llseek = noop_llseek,
};

static ssize_t OTG_CTL_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct tran_otg *o = dev_get_drvdata(dev);
	ssize_t ret;
	mutex_lock(&otg_lock);
	ret = sysfs_emit(buf, "mode=%d plug=%u hot=%u uncertain=%u error=%d\n",
			o->mode, o->plugged, o->hot, o->uncertain, o->last_error);
	mutex_unlock(&otg_lock); return ret;
}
static ssize_t OTG_CTL_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count)
{
	struct tran_otg *o = dev_get_drvdata(dev);
	int mode, ret;
	if (!capable(CAP_SYS_ADMIN)) return -EPERM;
	ret = kstrtoint(buf, 10, &mode); if (ret) return ret;
	mutex_lock(&otg_lock);
	ret = o->ready && !o->stopping ? enable_locked(o, mode) : -ESHUTDOWN;
	mutex_unlock(&otg_lock); return ret ?: count;
}
static DEVICE_ATTR_RW(OTG_CTL);
static struct attribute *otg_attrs[] = { &dev_attr_OTG_CTL.attr, NULL };
ATTRIBUTE_GROUPS(otg);

static void put_charger(void *data) { put_device(&((struct charger_device *)data)->dev); }
static void put_adapter(void *data) { put_device(&((struct adapter_device *)data)->dev); }
static void put_supply(void *data) { power_supply_put(data); }
static void put_role(void *data) { usb_role_switch_put(data); }
static int pin_pair(struct tran_otg *o, struct otg_pins *pair, const char *low, const char *high)
{
	pair->low = pinctrl_lookup_state(o->pins, low);
	if (IS_ERR(pair->low)) return PTR_ERR(pair->low);
	pair->high = pinctrl_lookup_state(o->pins, high);
	return IS_ERR(pair->high) ? PTR_ERR(pair->high) : 0;
}
static void otg_stop(void *data)
{
	struct tran_otg *o = data;
	mutex_lock(&otg_lock);
	o->stopping = true; o->ready = false;
	if (otg == o) otg = NULL;
	stop_locked(o);
	mutex_unlock(&otg_lock);
	unregister_adapter_device_notifier(o->pd, &o->pd_nb);
	unregister_charger_device_notifier(o->primary, &o->charger_nb);
	cancel_delayed_work_sync(&o->monitor);
	misc_deregister(&o->misc);
}

static int otg_probe(struct platform_device *pdev)
{
	struct tran_otg *o;
	struct device_node *node = pdev->dev.of_node;
	enum iio_chan_type type;
	u32 stop, warm, hysteresis, period;
	int ret;
	if (!of_property_read_bool(node, "transsion,experimental-port")) return -EPERM;
	o = devm_kzalloc(&pdev->dev, sizeof(*o), GFP_KERNEL); if (!o) return -ENOMEM;
	o->dev = &pdev->dev;
#define OTG_READ(name, field) do { ret = of_property_read_u32(node, name, &field); if (ret) return ret; } while (0)
	OTG_READ("otg_revercharge_limit_temp", stop);
	OTG_READ("otg_reverse_chg_limit_temp_step1", warm);
	OTG_READ("otg_reverse_chg_recovery_area", hysteresis);
	OTG_READ("boost_period", period);
	OTG_READ("transsion,otg-current-ua", o->normal_ua);
	OTG_READ("transsion,otg-warm-current-ua", o->warm_ua);
	OTG_READ("transsion,otg-boost-uv", o->boost_uv);
	OTG_READ("transsion,otg-min-battery-uv", o->min_battery_uv);
	OTG_READ("transsion,otg-max-vbus-uv", o->max_vbus_uv);
#undef OTG_READ
	if (!hysteresis || hysteresis > warm || warm >= stop || stop > 60 ||
	    !period || period > 2 || !o->warm_ua || o->warm_ua > o->normal_ua ||
	    o->normal_ua > 1200000 || o->boost_uv < 5000000 || o->boost_uv > 5300000 ||
	    o->min_battery_uv < 3000000 || o->min_battery_uv > 4400000 ||
	    o->max_vbus_uv <= o->boost_uv || o->max_vbus_uv > 6000000) return -ERANGE;
	o->stop_temp = stop; o->warm_temp = warm; o->hysteresis = hysteresis; o->period_ms = period * 1000;
	o->primary = get_charger_by_name("primary_chg"); if (!o->primary) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(o->dev, put_charger, o->primary); if (ret) return ret;
	if (of_property_read_bool(node, "support_ext_otg")) {
		o->secondary = get_charger_by_name("primary_dvchg"); if (!o->secondary) return -EPROBE_DEFER;
		ret = devm_add_action_or_reset(o->dev, put_charger, o->secondary); if (ret) return ret;
	}
	o->pd = get_adapter_by_name("pd_adapter"); if (!o->pd) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(o->dev, put_adapter, o->pd); if (ret) return ret;
	o->battery = power_supply_get_by_name("battery"); if (!o->battery) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(o->dev, put_supply, o->battery); if (ret) return ret;
	o->charger = power_supply_get_by_name("charger"); if (!o->charger) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(o->dev, put_supply, o->charger); if (ret) return ret;
	o->role = usb_role_switch_get(o->dev); if (IS_ERR(o->role)) return PTR_ERR(o->role);
	if (!o->role) return -ENODEV;
	ret = devm_add_action_or_reset(o->dev, put_role, o->role); if (ret) return ret;
	o->emark = devm_iio_channel_get(o->dev, "otg-emark"); if (IS_ERR(o->emark)) return PTR_ERR(o->emark);
	ret = iio_get_channel_type(o->emark, &type); if (ret || type != IIO_VOLTAGE) return ret ?: -EINVAL;
	o->pins = devm_pinctrl_get(o->dev); if (IS_ERR(o->pins)) return PTR_ERR(o->pins);
	ret = pin_pair(o, &o->power, "drvvbus_low", "drvvbus_high"); if (ret) return ret;
	ret = pin_pair(o, &o->meta, "meta_gpio_low", "meta_gpio_high"); if (ret) return ret;
	INIT_DELAYED_WORK(&o->monitor, monitor_work);
	o->charger_nb.notifier_call = charger_notify; o->pd_nb.notifier_call = pd_notify;
	o->misc = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR, .name = "otg_ftm", .fops = &factory_fops, .parent = o->dev, .mode = 0600 };
	platform_set_drvdata(pdev, o);
	mutex_lock(&otg_lock);
	if (otg || otg_generation == U64_MAX) { mutex_unlock(&otg_lock); return -EBUSY; }
	o->generation = ++otg_generation; otg = o;
	mutex_unlock(&otg_lock);
	ret = register_charger_device_notifier(o->primary, &o->charger_nb); if (ret) goto withdraw;
	ret = register_adapter_device_notifier(o->pd, &o->pd_nb); if (ret) goto charger_unregister;
	ret = misc_register(&o->misc); if (ret) goto pd_unregister;
	ret = devm_add_action_or_reset(o->dev, otg_stop, o); if (ret) return ret;
	mutex_lock(&otg_lock); o->ready = true; mutex_unlock(&otg_lock);
	return 0;
pd_unregister:
	unregister_adapter_device_notifier(o->pd, &o->pd_nb);
charger_unregister:
	unregister_charger_device_notifier(o->primary, &o->charger_nb);
	cancel_delayed_work_sync(&o->monitor);
withdraw:
	mutex_lock(&otg_lock); if (otg == o) otg = NULL; mutex_unlock(&otg_lock);
	return ret;
}

static int otg_suspend(struct device *dev)
{
	struct tran_otg *o = dev_get_drvdata(dev);
	int ret = 0;
	mutex_lock(&otg_lock); o->suspended = true;
	if (o->mode || o->uncertain) ret = stop_locked(o);
	mutex_unlock(&otg_lock);
	cancel_delayed_work_sync(&o->monitor);
	return ret;
}
static int otg_resume(struct device *dev)
{
	struct tran_otg *o = dev_get_drvdata(dev);
	mutex_lock(&otg_lock); o->suspended = false; mutex_unlock(&otg_lock); return 0;
}
static DEFINE_SIMPLE_DEV_PM_OPS(otg_pm, otg_suspend, otg_resume);
static void otg_shutdown(struct platform_device *pdev)
{
	struct tran_otg *o = platform_get_drvdata(pdev);
	int ret;
	mutex_lock(&otg_lock);
	o->stopping = true; o->ready = false;
	ret = stop_locked(o);
	mutex_unlock(&otg_lock);
	cancel_delayed_work_sync(&o->monitor);
	if (ret) dev_err(o->dev, "OTG shutdown failed: %d\n", ret);
}
static const struct of_device_id otg_match[] = { { .compatible = "tran,otg_fun" }, { } };
MODULE_DEVICE_TABLE(of, otg_match);
static struct platform_driver otg_driver = {
	.probe = otg_probe, .shutdown = otg_shutdown,
	.driver = { .name = "tran_otg", .of_match_table = otg_match, .dev_groups = otg_groups, .pm = pm_sleep_ptr(&otg_pm) },
};
module_platform_driver(otg_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Experimental X6833B OTG protection and owned boost controls");
