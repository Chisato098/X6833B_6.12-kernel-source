// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2026 xtrbasement
 * Adapted from mt6789-transsion/android_kernel_devices_modules
 * b04ff35de179f9f57a6c2a8d5a1fa2e380abae0d, drivers/power/supply/.
 * Transsion power class for X6833B. Devices are registered by their owners.
 */

#include <linux/module.h>
#include <linux/slab.h>
#include <linux/srcu.h>

#include "tran_common_class.h"

static inline struct tran_device *to_tran_device(struct device *dev)
{
	return container_of(dev, struct tran_device, dev);
}

int tran_dev_set_prop(struct tran_device *td, enum tran_common_prop prop,
		      const union com_propval *val)
{
	const struct tran_ops *ops;
	int idx, ret = -EOPNOTSUPP;

	if (!td || !val)
		return -EINVAL;
	idx = srcu_read_lock(&td->evt_nh.srcu);
	ops = srcu_dereference(td->ops, &td->evt_nh.srcu);
	if (ops && ops->set_prop)
		ret = ops->set_prop(td, prop, val);
	srcu_read_unlock(&td->evt_nh.srcu, idx);
	return ret;
}
EXPORT_SYMBOL(tran_dev_set_prop);

int tran_dev_get_prop(struct tran_device *td, enum tran_common_prop prop,
		      union com_propval *val)
{
	const struct tran_ops *ops;
	int idx, ret = -EOPNOTSUPP;

	if (!td || !val)
		return -EINVAL;
	idx = srcu_read_lock(&td->evt_nh.srcu);
	ops = srcu_dereference(td->ops, &td->evt_nh.srcu);
	if (ops && ops->get_prop)
		ret = ops->get_prop(td, prop, val);
	srcu_read_unlock(&td->evt_nh.srcu, idx);
	return ret;
}
EXPORT_SYMBOL(tran_dev_get_prop);

int register_tran_device_notifier(struct tran_device *td, struct notifier_block *nb)
{
	if (!td || !nb)
		return -EINVAL;
	return srcu_notifier_chain_register(&td->evt_nh, nb);
}
EXPORT_SYMBOL(register_tran_device_notifier);

int unregister_tran_device_notifier(struct tran_device *td, struct notifier_block *nb)
{
	if (!td || !nb)
		return -EINVAL;
	return srcu_notifier_chain_unregister(&td->evt_nh, nb);
}
EXPORT_SYMBOL(unregister_tran_device_notifier);

static ssize_t name_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	const char *name = to_tran_device(dev)->props.alias_name;

	return sysfs_emit(buf, "%s\n", name ?: "anonymous");
}
static DEVICE_ATTR_RO(name);

static ssize_t tran_wd_cmd_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	/* The legacy attribute is a command interface. It has no cached value. */
	return sysfs_emit(buf, "null\n");
}

static ssize_t tran_wd_cmd_store(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	union com_propval val = {};
	int ret;

	ret = kstrtoint(buf, 0, &val.intval);
	if (ret)
		return ret;
	ret = tran_dev_set_prop(to_tran_device(dev), TRAN_PROP_WD_CMD, &val);
	if (ret < 0)
		return ret;
	return count;
}
static DEVICE_ATTR_RW(tran_wd_cmd);

static struct attribute *tran_attrs[] = {
	&dev_attr_name.attr,
	&dev_attr_tran_wd_cmd.attr,
	NULL,
};
ATTRIBUTE_GROUPS(tran);

static const struct class tran_class = {
	.name = "tran_class",
	.dev_groups = tran_groups,
};

static void tran_device_release(struct device *dev)
{
	struct tran_device *td = to_tran_device(dev);

	srcu_cleanup_notifier_head(&td->evt_nh);
	kfree(td->props.alias_name);
	kfree(td);
}

struct tran_device *tran_device_register(const char *name, struct device *parent,
					 void *data, const struct tran_ops *ops,
					 const struct tran_properties *props)
{
	struct tran_device *td;
	int ret;

	if (!name || !*name)
		return ERR_PTR(-EINVAL);
	td = kzalloc(sizeof(*td), GFP_KERNEL);
	if (!td)
		return ERR_PTR(-ENOMEM);
	device_initialize(&td->dev);
	td->dev.class = &tran_class;
	td->dev.parent = parent;
	td->dev.release = tran_device_release;
	srcu_init_notifier_head(&td->evt_nh);
	tran_dev_set_drvdata(td, data);
	RCU_INIT_POINTER(td->ops, ops);
	if (props && props->alias_name) {
		td->props.alias_name = kstrdup(props->alias_name, GFP_KERNEL);
		if (!td->props.alias_name) {
			ret = -ENOMEM;
			goto put;
		}
	}
	ret = dev_set_name(&td->dev, "%s", name);
	if (ret)
		goto put;
	ret = device_add(&td->dev);
	if (!ret)
		return td;
put:
	tran_device_put(td);
	return ERR_PTR(ret);
}
EXPORT_SYMBOL(tran_device_register);

void tran_device_unregister(struct tran_device *td)
{
	if (!td)
		return;
	/* Lookups can hold a reference beyond device removal. Drain callbacks
	 * before the provider releases its private data or unloads.
	 */
	device_del(&td->dev);
	rcu_assign_pointer(td->ops, NULL);
	synchronize_srcu(&td->evt_nh.srcu);
	tran_dev_set_drvdata(td, NULL);
	tran_device_put(td);
}
EXPORT_SYMBOL(tran_device_unregister);

struct tran_device *tran_get_by_name(const char *name)
{
	struct device *dev;

	if (!name)
		return NULL;
	dev = class_find_device_by_name(&tran_class, name);
	return dev ? to_tran_device(dev) : NULL;
}
EXPORT_SYMBOL(tran_get_by_name);

static int __init tran_class_init(void)
{
	return class_register(&tran_class);
}

static void __exit tran_class_exit(void)
{
	class_unregister(&tran_class);
}

module_init(tran_class_init);
module_exit(tran_class_exit);

MODULE_DESCRIPTION("Transsion common power device class for Infinix X6833B");
MODULE_LICENSE("GPL v2");
