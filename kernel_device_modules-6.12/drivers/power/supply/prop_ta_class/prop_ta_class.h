/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2023 Transsion Inc.
 * Adapted from tc_ta_class.h (GT30) and prop_ta_class.h (LH8n).
 * X6833B uses the V908 operation order, including support at slot 14.
 */
#ifndef _PROP_TA_CLASS_H
#define _PROP_TA_CLASS_H

#include <linux/device.h>

struct prop_ta_classdev;

struct prop_ta_ops {
	int (*get_verinfo)(struct prop_ta_classdev *ta, u8 *buf, u32 len);
	int (*get_fwcode)(struct prop_ta_classdev *ta, u8 *buf, u32 len);
	int (*get_mfinfo)(struct prop_ta_classdev *ta, u8 *buf, u32 len);
	int (*get_datecode)(struct prop_ta_classdev *ta, u8 *buf, u32 len);
	int (*get_min_voltage)(struct prop_ta_classdev *ta, u32 *mv);
	int (*get_max_voltage)(struct prop_ta_classdev *ta, u32 *mv);
	int (*get_min_current)(struct prop_ta_classdev *ta, u32 *ma);
	int (*get_max_current)(struct prop_ta_classdev *ta, u32 *ma);
	int (*get_output_voltage)(struct prop_ta_classdev *ta, u32 *mv);
	int (*get_output_current)(struct prop_ta_classdev *ta, u32 *ma);
	int (*get_status)(struct prop_ta_classdev *ta, u32 *status);
	int (*get_temp1)(struct prop_ta_classdev *ta, u32 *temp);
	int (*get_temp2)(struct prop_ta_classdev *ta, u32 *temp);
	int (*set_output_control)(struct prop_ta_classdev *ta, u32 control);
	int (*get_output_control_support)(struct prop_ta_classdev *ta, bool *supported);
	int (*set_mode)(struct prop_ta_classdev *ta, u32 mode);
	int (*set_voltage)(struct prop_ta_classdev *ta, u32 mv);
	int (*set_current)(struct prop_ta_classdev *ta, u32 ma);
	int (*suspend)(struct prop_ta_classdev *ta);
	int (*resume)(struct prop_ta_classdev *ta);
	int (*set_voltage_current)(struct prop_ta_classdev *ta, u32 mv, u32 ma);
	int (*get_output_voltage_current)(struct prop_ta_classdev *ta, u32 *mv, u32 *ma);
	int (*authentication)(struct prop_ta_classdev *ta);
	int (*enable_wdt)(struct prop_ta_classdev *ta, bool enable);
	int (*set_wdt)(struct prop_ta_classdev *ta, u32 ms);
	int (*get_power_limit)(struct prop_ta_classdev *ta, u32 *power);
	int (*get_max_power_duration)(struct prop_ta_classdev *ta, u32 *duration);
};

struct prop_ta_classdev {
	const char *name;
	struct device *dev;
	const struct prop_ta_ops *ops;
	const struct attribute_group **groups;
};

/* Owners serialize registration/removal and keep their ops stable until removal. */
int prop_ta_classdev_register(struct device *parent, struct prop_ta_classdev *ta);
void prop_ta_classdev_unregister(struct prop_ta_classdev *ta);
int devm_prop_ta_classdev_register(struct device *parent, struct prop_ta_classdev *ta);

/* A lookup returns a referenced handle. Use the accessors, then drop it. */
struct prop_ta_classdev *prop_ta_device_get_by_name(const char *name);

static inline void prop_ta_device_put(struct prop_ta_classdev *ta)
{
	if (ta)
		put_device(ta->dev);
}

int prop_ta_device_get_verinfo(struct prop_ta_classdev *ta, u8 *buf, u32 len);
int prop_ta_device_get_fwcode(struct prop_ta_classdev *ta, u8 *buf, u32 len);
int prop_ta_device_get_mfinfo(struct prop_ta_classdev *ta, u8 *buf, u32 len);
int prop_ta_device_get_datecode(struct prop_ta_classdev *ta, u8 *buf, u32 len);
int prop_ta_device_get_min_voltage(struct prop_ta_classdev *ta, u32 *mv);
int prop_ta_device_get_max_voltage(struct prop_ta_classdev *ta, u32 *mv);
int prop_ta_device_get_min_current(struct prop_ta_classdev *ta, u32 *ma);
int prop_ta_device_get_max_current(struct prop_ta_classdev *ta, u32 *ma);
int prop_ta_device_get_output_voltage(struct prop_ta_classdev *ta, u32 *mv);
int prop_ta_device_get_output_current(struct prop_ta_classdev *ta, u32 *ma);
int prop_ta_device_get_status(struct prop_ta_classdev *ta, u32 *status);
int prop_ta_device_get_temp1(struct prop_ta_classdev *ta, u32 *temp);
int prop_ta_device_get_temp2(struct prop_ta_classdev *ta, u32 *temp);
int prop_ta_device_set_output_control(struct prop_ta_classdev *ta, u32 control);
int prop_ta_device_get_output_control_support(struct prop_ta_classdev *ta, bool *supported);
int prop_ta_device_set_mode(struct prop_ta_classdev *ta, u32 mode);
int prop_ta_device_set_voltage(struct prop_ta_classdev *ta, u32 mv);
int prop_ta_device_set_current(struct prop_ta_classdev *ta, u32 ma);
int prop_ta_device_set_voltage_current(struct prop_ta_classdev *ta, u32 mv, u32 ma);
int prop_ta_device_get_output_voltage_current(struct prop_ta_classdev *ta, u32 *mv, u32 *ma);
int prop_ta_device_authentication(struct prop_ta_classdev *ta);
int prop_ta_device_enable_wdt(struct prop_ta_classdev *ta, bool enable);
int prop_ta_device_set_wdt(struct prop_ta_classdev *ta, u32 ms);
int prop_ta_device_get_power_limit(struct prop_ta_classdev *ta, u32 *power);
int prop_ta_device_get_max_power_duration(struct prop_ta_classdev *ta, u32 *duration);

#endif
