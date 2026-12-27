/* SPDX-License-Identifier: GPL-2.0-only */
/* Adapted from the X6837 GPL-2.0 Transsion power class by xtrbasement. */
#ifndef X6833B_TRAN_COMMON_CLASS_H
#define X6833B_TRAN_COMMON_CLASS_H

#include <linux/device.h>
#include <linux/notifier.h>

enum tran_common_prop {
	TRAN_PROP_UNKNOWN = 0,
	TRAN_PROP_WD_CMD = 1,
	TRAN_PROP_MAX,
};

union com_propval {
	int intval;
	const char *strval;
};

struct tran_properties {
	const char *alias_name;
};

struct tran_device;

struct tran_ops {
	int (*set_prop)(struct tran_device *td, enum tran_common_prop prop,
			const union com_propval *val);
	int (*get_prop)(struct tran_device *td, enum tran_common_prop prop,
			union com_propval *val);
};

struct tran_device {
	struct device dev;
	struct srcu_notifier_head evt_nh;
	const struct tran_ops __rcu *ops;
	struct tran_properties props;
};

static inline void *tran_dev_get_drvdata(const struct tran_device *td)
{
	return dev_get_drvdata(&td->dev);
}

static inline void tran_dev_set_drvdata(struct tran_device *td, void *data)
{
	dev_set_drvdata(&td->dev, data);
}

struct tran_device *tran_device_register(const char *name, struct device *parent,
					 void *data, const struct tran_ops *ops,
					 const struct tran_properties *props);
/* Call from outside property and notifier callbacks, before freeing data. */
void tran_device_unregister(struct tran_device *td);

/* Pair a successful lookup with tran_device_put(). */
struct tran_device *tran_get_by_name(const char *name);

static inline void tran_device_put(struct tran_device *td)
{
	put_device(&td->dev);
}

int tran_dev_set_prop(struct tran_device *td, enum tran_common_prop prop,
		      const union com_propval *val);
int tran_dev_get_prop(struct tran_device *td, enum tran_common_prop prop,
		      union com_propval *val);
int register_tran_device_notifier(struct tran_device *td, struct notifier_block *nb);
int unregister_tran_device_notifier(struct tran_device *td, struct notifier_block *nb);

#endif
