// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2023 Transsion Inc.
 * X6833B travel adapter class. Based on Transsion tc_ta_class (GT30,
 * 078351be159afae2fdd000480a30f0036acd7172) and the LH8n prop_ta_class
 * interface (13915a173da6be7cf8e768574016f2b11740041e).
 */

#include <linux/module.h>
#include <linux/pm.h>
#include <linux/slab.h>
#include <linux/srcu.h>

#include "prop_ta_class.h"

/*
 * The provider embeds its classdev in its own driver data. A device reference
 * alone cannot keep that memory alive past unbind. Keep referenced handles
 * separate and let removal drain even callbacks that sleep during I2C I/O.
 */
struct prop_ta_entry {
	struct device dev;
	struct prop_ta_classdev handle;
	struct prop_ta_classdev __rcu *provider;
	struct srcu_struct srcu;
};

static struct prop_ta_entry *to_entry(struct device *dev)
{
	return container_of(dev, struct prop_ta_entry, dev);
}

/* Keep the operation's original prototype for indirect call checking. */
#define TA_CALL(ta, fn, fallback, ...) ({					\
	struct prop_ta_classdev *handle = (ta);					\
	int result = -EINVAL;							\
										\
	if (handle && handle->dev) {						\
		struct prop_ta_entry *entry = to_entry(handle->dev);		\
		int idx = srcu_read_lock(&entry->srcu);				\
		struct prop_ta_classdev *owner;					\
										\
		owner = srcu_dereference(entry->provider, &entry->srcu);	\
		result = owner ? (fallback) : -ENODEV;				\
		if (owner && owner->ops) {					\
			__auto_type op = owner->ops->fn;			\
										\
			if (op)							\
				result = op(owner, ##__VA_ARGS__);		\
		}								\
		srcu_read_unlock(&entry->srcu, idx);				\
	}									\
	result;									\
})

int prop_ta_device_get_verinfo(struct prop_ta_classdev *ta, u8 *buf, u32 len)
{
	return buf && len ? TA_CALL(ta, get_verinfo, -ENOTSUPP, buf, len) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_verinfo);

int prop_ta_device_get_fwcode(struct prop_ta_classdev *ta, u8 *buf, u32 len)
{
	return buf && len ? TA_CALL(ta, get_fwcode, -ENOTSUPP, buf, len) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_fwcode);

int prop_ta_device_get_mfinfo(struct prop_ta_classdev *ta, u8 *buf, u32 len)
{
	return buf && len ? TA_CALL(ta, get_mfinfo, -ENOTSUPP, buf, len) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_mfinfo);

int prop_ta_device_get_datecode(struct prop_ta_classdev *ta, u8 *buf, u32 len)
{
	return buf && len ? TA_CALL(ta, get_datecode, -ENOTSUPP, buf, len) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_datecode);

int prop_ta_device_get_min_voltage(struct prop_ta_classdev *ta, u32 *mv)
{
	return mv ? TA_CALL(ta, get_min_voltage, -ENOTSUPP, mv) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_min_voltage);

int prop_ta_device_get_max_voltage(struct prop_ta_classdev *ta, u32 *mv)
{
	return mv ? TA_CALL(ta, get_max_voltage, -ENOTSUPP, mv) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_max_voltage);

int prop_ta_device_get_min_current(struct prop_ta_classdev *ta, u32 *ma)
{
	return ma ? TA_CALL(ta, get_min_current, -ENOTSUPP, ma) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_min_current);

int prop_ta_device_get_max_current(struct prop_ta_classdev *ta, u32 *ma)
{
	return ma ? TA_CALL(ta, get_max_current, -ENOTSUPP, ma) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_max_current);

int prop_ta_device_get_output_voltage(struct prop_ta_classdev *ta, u32 *mv)
{
	return mv ? TA_CALL(ta, get_output_voltage, -ENOTSUPP, mv) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_output_voltage);

int prop_ta_device_get_output_current(struct prop_ta_classdev *ta, u32 *ma)
{
	return ma ? TA_CALL(ta, get_output_current, -ENOTSUPP, ma) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_output_current);

int prop_ta_device_get_status(struct prop_ta_classdev *ta, u32 *status)
{
	return status ? TA_CALL(ta, get_status, -ENOTSUPP, status) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_status);

int prop_ta_device_get_temp1(struct prop_ta_classdev *ta, u32 *temp)
{
	return temp ? TA_CALL(ta, get_temp1, -ENOTSUPP, temp) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_temp1);

int prop_ta_device_get_temp2(struct prop_ta_classdev *ta, u32 *temp)
{
	return temp ? TA_CALL(ta, get_temp2, -ENOTSUPP, temp) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_temp2);

int prop_ta_device_set_output_control(struct prop_ta_classdev *ta, u32 control)
{
	return TA_CALL(ta, set_output_control, -ENOTSUPP, control);
}
EXPORT_SYMBOL_GPL(prop_ta_device_set_output_control);

int prop_ta_device_get_output_control_support(struct prop_ta_classdev *ta, bool *supported)
{
	return supported ? TA_CALL(ta, get_output_control_support, -ENOTSUPP, supported) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_output_control_support);

int prop_ta_device_set_mode(struct prop_ta_classdev *ta, u32 mode)
{
	return TA_CALL(ta, set_mode, -ENOTSUPP, mode);
}
EXPORT_SYMBOL_GPL(prop_ta_device_set_mode);

int prop_ta_device_set_voltage(struct prop_ta_classdev *ta, u32 mv)
{
	return TA_CALL(ta, set_voltage, -ENOTSUPP, mv);
}
EXPORT_SYMBOL_GPL(prop_ta_device_set_voltage);

int prop_ta_device_set_current(struct prop_ta_classdev *ta, u32 ma)
{
	return TA_CALL(ta, set_current, -ENOTSUPP, ma);
}
EXPORT_SYMBOL_GPL(prop_ta_device_set_current);

int prop_ta_device_set_voltage_current(struct prop_ta_classdev *ta, u32 mv, u32 ma)
{
	return TA_CALL(ta, set_voltage_current, -ENOTSUPP, mv, ma);
}
EXPORT_SYMBOL_GPL(prop_ta_device_set_voltage_current);

int prop_ta_device_get_output_voltage_current(struct prop_ta_classdev *ta, u32 *mv, u32 *ma)
{
	return mv && ma ? TA_CALL(ta, get_output_voltage_current, -ENOTSUPP, mv, ma) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_output_voltage_current);

int prop_ta_device_authentication(struct prop_ta_classdev *ta)
{
	return TA_CALL(ta, authentication, -ENOTSUPP);
}
EXPORT_SYMBOL_GPL(prop_ta_device_authentication);

int prop_ta_device_enable_wdt(struct prop_ta_classdev *ta, bool enable)
{
	return TA_CALL(ta, enable_wdt, -ENOTSUPP, enable);
}
EXPORT_SYMBOL_GPL(prop_ta_device_enable_wdt);

int prop_ta_device_set_wdt(struct prop_ta_classdev *ta, u32 ms)
{
	return TA_CALL(ta, set_wdt, -ENOTSUPP, ms);
}
EXPORT_SYMBOL_GPL(prop_ta_device_set_wdt);

int prop_ta_device_get_power_limit(struct prop_ta_classdev *ta, u32 *power)
{
	return power ? TA_CALL(ta, get_power_limit, -ENOTSUPP, power) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_power_limit);

int prop_ta_device_get_max_power_duration(struct prop_ta_classdev *ta, u32 *duration)
{
	return duration ? TA_CALL(ta, get_max_power_duration, -ENOTSUPP, duration) : -EINVAL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_max_power_duration);

static int prop_ta_suspend(struct device *dev)
{
	return TA_CALL(&to_entry(dev)->handle, suspend, 0);
}

static int prop_ta_resume(struct device *dev)
{
	return TA_CALL(&to_entry(dev)->handle, resume, 0);
}

static DEFINE_SIMPLE_DEV_PM_OPS(prop_ta_pm, prop_ta_suspend, prop_ta_resume);

static const struct class prop_ta_class = {
	.name = "prop_ta",
	.pm = pm_sleep_ptr(&prop_ta_pm),
};

static void prop_ta_release(struct device *dev)
{
	struct prop_ta_entry *entry = to_entry(dev);

	cleanup_srcu_struct(&entry->srcu);
	kfree(entry);
}

int prop_ta_classdev_register(struct device *parent, struct prop_ta_classdev *ta)
{
	struct prop_ta_entry *entry;
	int ret;

	if (!ta || !ta->name || !*ta->name || strchr(ta->name, '/'))
		return -EINVAL;
	if (ta->dev)
		return -EBUSY;
	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry)
		return -ENOMEM;
	ret = init_srcu_struct(&entry->srcu);
	if (ret) {
		kfree(entry);
		return ret;
	}
	device_initialize(&entry->dev);
	entry->dev.class = &prop_ta_class;
	entry->dev.release = prop_ta_release;
	entry->dev.parent = parent;
	entry->dev.groups = ta->groups;
	dev_set_drvdata(&entry->dev, ta);
	ret = dev_set_name(&entry->dev, "%s", ta->name);
	if (ret)
		goto put;
	entry->handle.name = dev_name(&entry->dev);
	entry->handle.dev = &entry->dev;
	ta->dev = &entry->dev;
	RCU_INIT_POINTER(entry->provider, ta);
	ret = device_add(&entry->dev);
	if (!ret)
		return 0;
	ta->dev = NULL;
put:
	put_device(&entry->dev);
	return ret;
}
EXPORT_SYMBOL_GPL(prop_ta_classdev_register);

void prop_ta_classdev_unregister(struct prop_ta_classdev *ta)
{
	struct prop_ta_entry *entry;

	if (!ta || !ta->dev)
		return;
	entry = to_entry(ta->dev);
	if (ta == &entry->handle)
		return;
	device_del(&entry->dev);
	rcu_assign_pointer(entry->provider, NULL);
	synchronize_srcu(&entry->srcu);
	dev_set_drvdata(&entry->dev, NULL);
	entry->dev.groups = NULL;
	ta->dev = NULL;
	put_device(&entry->dev);
}
EXPORT_SYMBOL_GPL(prop_ta_classdev_unregister);

static void prop_ta_remove(void *data)
{
	prop_ta_classdev_unregister(data);
}

int devm_prop_ta_classdev_register(struct device *parent, struct prop_ta_classdev *ta)
{
	int ret;

	if (!parent)
		return -EINVAL;
	ret = prop_ta_classdev_register(parent, ta);
	if (ret)
		return ret;
	return devm_add_action_or_reset(parent, prop_ta_remove, ta);
}
EXPORT_SYMBOL_GPL(devm_prop_ta_classdev_register);

static int prop_ta_match(struct device *dev, const void *name)
{
	return !strcmp(dev_name(dev), name);
}

struct prop_ta_classdev *prop_ta_device_get_by_name(const char *name)
{
	struct device *dev;

	if (!name || !*name)
		return NULL;
	dev = class_find_device(&prop_ta_class, NULL, name, prop_ta_match);
	return dev ? &to_entry(dev)->handle : NULL;
}
EXPORT_SYMBOL_GPL(prop_ta_device_get_by_name);

static int __init prop_ta_init(void)
{
	return class_register(&prop_ta_class);
}

static void __exit prop_ta_exit(void)
{
	class_unregister(&prop_ta_class);
}

module_init(prop_ta_init);
module_exit(prop_ta_exit);

MODULE_DESCRIPTION("Transsion X6833B proprietary travel adapter class");
MODULE_LICENSE("GPL v2");
