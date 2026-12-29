// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2019 MediaTek Inc.
 * Author Wy Chuang<wy.chuang@mediatek.com>
 */

#include <linux/module.h>
#include <linux/stat.h>
#include <linux/init.h>
#include <linux/ctype.h>
#include <linux/err.h>
#include <linux/slab.h>

#include "adapter_class.h"

static struct class *adapter_class;

/* Private operation lifetime domain, separate from notifier synchronization.
 * Keep the public structure/layout unchanged for existing provider CRCs.
 */
struct adapter_entry {
	struct adapter_device adapter;
	struct srcu_struct calls;
};

static struct adapter_entry *adapter_to_entry(struct adapter_device *adapter)
{
	return container_of(adapter, struct adapter_entry, adapter);
}

static ssize_t name_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct adapter_device *adapter_dev = to_adapter_device(dev);

	return snprintf(buf, 20, "%s\n",
		       adapter_dev->props.alias_name ?
		       adapter_dev->props.alias_name : "anonymous");
}

static void adapter_device_release(struct device *dev)
{
	struct adapter_device *adapter_dev = to_adapter_device(dev);
	struct adapter_entry *entry = adapter_to_entry(adapter_dev);

	cleanup_srcu_struct(&entry->calls);
	srcu_cleanup_notifier_head(&adapter_dev->evt_nh);
	lockdep_unregister_key(&adapter_dev->key);
	kfree(entry);
}

/* Clients retain the lookup's device reference across the call. Unregister
 * drains sleeping operations before the provider frees its data. Do not share
 * the notifier domain: an operation may unregister a notifier on its device.
 */
#define ADAPTER_CALL(dev, method, ...) ({				\
	struct adapter_device *adapter = (dev);				\
	int ret = -EOPNOTSUPP;						\
	if (adapter) {							\
		const struct adapter_ops *ops;				\
		struct srcu_struct *calls = &adapter_to_entry(adapter)->calls; \
		int idx = srcu_read_lock(calls);				\
		ops = READ_ONCE(adapter->ops);				\
		if (!ops)						\
			ret = -ENODEV;					\
		else if (ops->method)					\
			ret = ops->method(adapter, ##__VA_ARGS__);		\
		srcu_read_unlock(calls, idx);				\
	}								\
	ret;								\
})

int adapter_dev_get_property(struct adapter_device *adapter_dev,
	enum adapter_property sta)
{
	return ADAPTER_CALL(adapter_dev, get_property, sta);
}
EXPORT_SYMBOL(adapter_dev_get_property);

int adapter_dev_get_status(struct adapter_device *adapter_dev,
	struct adapter_status *sta)
{
	return sta ? ADAPTER_CALL(adapter_dev, get_status, sta) : -EINVAL;
}
EXPORT_SYMBOL(adapter_dev_get_status);

int adapter_dev_get_output(struct adapter_device *adapter_dev, int *mV, int *mA)
{
	return mV && mA ? ADAPTER_CALL(adapter_dev, get_output, mV, mA) : -EINVAL;
}
EXPORT_SYMBOL(adapter_dev_get_output);

int adapter_dev_set_cap(struct adapter_device *adapter_dev,
	enum adapter_cap_type type,
	int mV, int mA)
{
	return ADAPTER_CALL(adapter_dev, set_cap, type, mV, mA);
}
EXPORT_SYMBOL(adapter_dev_set_cap);


int adapter_dev_get_cap(struct adapter_device *adapter_dev,
	enum adapter_cap_type type,
	struct adapter_power_cap *cap)
{
	return cap ? ADAPTER_CALL(adapter_dev, get_cap, type, cap) : -EINVAL;
}
EXPORT_SYMBOL(adapter_dev_get_cap);

int adapter_dev_authentication(struct adapter_device *adapter_dev,
			       struct adapter_auth_data *data)
{
	return data ? ADAPTER_CALL(adapter_dev, authentication, data) : -EINVAL;
}
EXPORT_SYMBOL(adapter_dev_authentication);

int adapter_dev_is_cc(struct adapter_device *adapter_dev, bool *cc)
{
	return cc ? ADAPTER_CALL(adapter_dev, is_cc, cc) : -EINVAL;
}
EXPORT_SYMBOL(adapter_dev_is_cc);

int adapter_dev_set_wdt(struct adapter_device *adapter_dev, u32 ms)
{
	return ADAPTER_CALL(adapter_dev, set_wdt, ms);
}
EXPORT_SYMBOL(adapter_dev_set_wdt);

int adapter_dev_enable_wdt(struct adapter_device *adapter_dev, bool en)
{
	return ADAPTER_CALL(adapter_dev, enable_wdt, en);
}
EXPORT_SYMBOL(adapter_dev_enable_wdt);

int adapter_dev_sync_volt(struct adapter_device *adapter_dev, u32 mV)
{
	return ADAPTER_CALL(adapter_dev, sync_volt, mV);
}
EXPORT_SYMBOL(adapter_dev_sync_volt);

int adapter_dev_send_hardreset(struct adapter_device *adapter_dev)
{
	return ADAPTER_CALL(adapter_dev, send_hardreset);
}
EXPORT_SYMBOL(adapter_dev_send_hardreset);

int adapter_dev_exit_mode(struct adapter_device *adapter_dev)
{
	return ADAPTER_CALL(adapter_dev, exit_mode);
}
EXPORT_SYMBOL(adapter_dev_exit_mode);

static DEVICE_ATTR_RO(name);

static struct attribute *adapter_class_attrs[] = {
	&dev_attr_name.attr,
	NULL,
};

static const struct attribute_group adapter_group = {
	.attrs = adapter_class_attrs,
};

static const struct attribute_group *adapter_groups[] = {
	&adapter_group,
	NULL,
};

int register_adapter_device_notifier(struct adapter_device *adapter_dev,
				struct notifier_block *nb)
{
	int ret = 0;

	if (!adapter_dev)
		return -ENODEV;

	ret = srcu_notifier_chain_register(&adapter_dev->evt_nh, nb);
	return ret;
}
EXPORT_SYMBOL(register_adapter_device_notifier);

int unregister_adapter_device_notifier(struct adapter_device *adapter_dev,
				struct notifier_block *nb)
{
	if (!adapter_dev)
		return -ENODEV;

	return srcu_notifier_chain_unregister(&adapter_dev->evt_nh, nb);
}
EXPORT_SYMBOL(unregister_adapter_device_notifier);

/**
 * adapter_device_register - create and register a new object of
 *   adapter_device class.
 * @name: the name of the new object
 * @parent: a pointer to the parent device
 * @devdata: an optional pointer to be stored for private driver use.
 * The methods may retrieve it by using adapter_get_data(adapter_dev).
 * @ops: the charger operations structure.
 *
 * Creates and registers new charger device. Returns either an
 * ERR_PTR() or a pointer to the newly allocated device.
 */
struct adapter_device *adapter_device_register(const char *name,
		struct device *parent, void *devdata,
		const struct adapter_ops *ops,
		const struct adapter_properties *props)
{
	struct adapter_device *adapter_dev;
	struct adapter_entry *entry;
	struct srcu_notifier_head *head;
	int rc;

	if (!name || !*name || strchr(name, '/') || !ops)
		return ERR_PTR(-EINVAL);
	pr_notice("%s: name=%s\n", __func__, name);
	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry)
		return ERR_PTR(-ENOMEM);
	rc = init_srcu_struct(&entry->calls);
	if (rc) {
		kfree(entry);
		return ERR_PTR(rc);
	}
	adapter_dev = &entry->adapter;

	head = &adapter_dev->evt_nh;
	srcu_init_notifier_head(head);
	/* Rename srcu's lock to avoid LockProve warning */
	lockdep_register_key(&adapter_dev->key);
	lockdep_init_map(&(&head->srcu)->dep_map, name, &adapter_dev->key, 0);
	mutex_init(&adapter_dev->ops_lock);
	adapter_dev->dev.class = adapter_class;
	adapter_dev->dev.parent = parent;
	adapter_dev->dev.release = adapter_device_release;
	device_initialize(&adapter_dev->dev);
	rc = dev_set_name(&adapter_dev->dev, "%s", name);
	if (rc)
		goto put;
	dev_set_drvdata(&adapter_dev->dev, devdata);
	adapter_dev->driver_data = devdata;
	adapter_dev->ops = ops;

	/* Copy properties */
	if (props) {
		memcpy(&adapter_dev->props, props,
		       sizeof(struct adapter_properties));
	}
	rc = device_add(&adapter_dev->dev);
	if (!rc)
		return adapter_dev;
put:
	put_device(&adapter_dev->dev);
	return ERR_PTR(rc);
}
EXPORT_SYMBOL(adapter_device_register);

/**
 * adapter_device_unregister - unregisters a switching charger device
 * object.
 * @adapter_dev: the switching charger device object to be unregistered
 * and freed.
 *
 * Unregisters a previously registered via adapter_device_register object.
 */
void adapter_device_unregister(struct adapter_device *adapter_dev)
{
	if (!adapter_dev)
		return;

	mutex_lock(&adapter_dev->ops_lock);
	WRITE_ONCE(adapter_dev->ops, NULL);
	mutex_unlock(&adapter_dev->ops_lock);
	synchronize_srcu(&adapter_to_entry(adapter_dev)->calls);
	WRITE_ONCE(adapter_dev->driver_data, NULL);
	dev_set_drvdata(&adapter_dev->dev, NULL);
	device_unregister(&adapter_dev->dev);
}
EXPORT_SYMBOL(adapter_device_unregister);


static int adapter_match_device_by_name(struct device *dev,
	const void *data)
{
	const char *name = data;

	return strcmp(dev_name(dev), name) == 0;
}

struct adapter_device *get_adapter_by_name(const char *name)
{
	struct device *dev;

	if (!name)
		return (struct adapter_device *)NULL;
	dev = class_find_device(adapter_class, NULL, name,
				adapter_match_device_by_name);

	return dev ? to_adapter_device(dev) : NULL;

}
EXPORT_SYMBOL(get_adapter_by_name);

static void __exit adapter_class_exit(void)
{
	class_destroy(adapter_class);
}

static int __init adapter_class_init(void)
{
	adapter_class = class_create("Charging Adapter");
	if (IS_ERR(adapter_class)) {
		pr_notice("Unable to create Charging Adapter class; errno = %ld\n",
			PTR_ERR(adapter_class));
		return PTR_ERR(adapter_class);
	}
	adapter_class->dev_groups = adapter_groups;
	return 0;
}

module_init(adapter_class_init);
module_exit(adapter_class_exit);

MODULE_DESCRIPTION("Adapter Class Device");
MODULE_AUTHOR("Wy Chuang <wy.chuang@mediatek.com>");
MODULE_LICENSE("GPL");
