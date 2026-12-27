// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2023 Transsion Inc.
 * Adapted from GT30 tc_charger_class (blob 4885e269dd83e9d8882b0473c88d38718a61950f).
 * Preserve the individual V908 fallback errors for unsupported operations.
 */

#include <linux/module.h>
#include <linux/srcu.h>

#include "charger_class_internal.h"
#include "charger_transsion.h"

/* Callers hold a charger reference; the provider can disappear during unbind. */
#define TRAN_CALL(dev, method, fallback, ...) ({				\
	struct charger_device *charger = (dev);				\
	int result = (fallback);					\
									\
	if (charger) {							\
		struct charger_entry *entry = charger_to_entry(charger);\
		struct srcu_struct *srcu = &entry->calls;		\
		const struct tran_charger_ops *ops;			\
		int idx = srcu_read_lock(srcu);				\
									\
		ops = srcu_dereference(entry->extra, srcu);		\
		if (ops) {						\
			__auto_type op = ops->method;			\
									\
			if (op)						\
				result = op(charger, ##__VA_ARGS__);	\
		}							\
		srcu_read_unlock(srcu, idx);				\
	}								\
	result;								\
})

int charger_dev_get_termination_status(struct charger_device *dev)
{
	return TRAN_CALL(dev, get_termination_status, -ENOTSUPP);
}
EXPORT_SYMBOL_GPL(charger_dev_get_termination_status);

int charger_dev_get_aicr_state(struct charger_device *dev, bool *state)
{
	if (!state)
		return -EINVAL;
	return TRAN_CALL(dev, get_aicr_state, -ENOTSUPP, state);
}
EXPORT_SYMBOL_GPL(charger_dev_get_aicr_state);

int charger_dev_set_run_spec(struct charger_device *dev, u32 value)
{
	return TRAN_CALL(dev, set_run_spec, -EOPNOTSUPP, value);
}
EXPORT_SYMBOL_GPL(charger_dev_set_run_spec);

int charger_dev_set_boost_voltage(struct charger_device *dev, u32 value)
{
	return TRAN_CALL(dev, set_boost_voltage, -ENOTSUPP, value);
}
EXPORT_SYMBOL_GPL(charger_dev_set_boost_voltage);

int charger_dev_set_ircmp(struct charger_device *dev, u32 value)
{
	return TRAN_CALL(dev, set_ircmp, -EOPNOTSUPP, value);
}
EXPORT_SYMBOL_GPL(charger_dev_set_ircmp);

int charger_dev_set_ivcmp(struct charger_device *dev, u32 value)
{
	return TRAN_CALL(dev, set_ivcmp, -EOPNOTSUPP, value);
}
EXPORT_SYMBOL_GPL(charger_dev_set_ivcmp);

int charger_dev_set_ffc_sw_eoc(struct charger_device *dev, bool en)
{
	return TRAN_CALL(dev, set_ffc_sw_eoc, -EOPNOTSUPP, en);
}
EXPORT_SYMBOL_GPL(charger_dev_set_ffc_sw_eoc);

int charger_dev_set_dp_0_6_v(struct charger_device *dev)
{
	return TRAN_CALL(dev, set_dp_0_6_v, -ENOTSUPP);
}
EXPORT_SYMBOL_GPL(charger_dev_set_dp_0_6_v);

int charger_dev_set_dp_3_0_v(struct charger_device *dev, bool en)
{
	return TRAN_CALL(dev, set_dp_3_0_v, -ENOTSUPP, en);
}
EXPORT_SYMBOL_GPL(charger_dev_set_dp_3_0_v);

int charger_dev_set_dm_0_6_v(struct charger_device *dev)
{
	return TRAN_CALL(dev, set_dm_0_6_v, -ENOTSUPP);
}
EXPORT_SYMBOL_GPL(charger_dev_set_dm_0_6_v);

int charger_dev_set_dm_dp_dm_recover(struct charger_device *dev)
{
	return TRAN_CALL(dev, set_dm_dp_dm_recover, -ENOTSUPP);
}
EXPORT_SYMBOL_GPL(charger_dev_set_dm_dp_dm_recover);

int charger_dev_set_tc30_gpio_enable(struct charger_device *dev, bool en)
{
	return TRAN_CALL(dev, set_tc30_gpio_enable, -ENOTSUPP, en);
}
EXPORT_SYMBOL_GPL(charger_dev_set_tc30_gpio_enable);

int charger_dev_set_dp(struct charger_device *dev, enum dpdm_ctrl_status status)
{
	return TRAN_CALL(dev, set_dp, -ENOTSUPP, status);
}
EXPORT_SYMBOL_GPL(charger_dev_set_dp);

int charger_dev_set_dm(struct charger_device *dev, enum dpdm_ctrl_status status)
{
	return TRAN_CALL(dev, set_dm, -ENOTSUPP, status);
}
EXPORT_SYMBOL_GPL(charger_dev_set_dm);

int charger_dev_set_dp_dm_coupler(struct charger_device *dev, enum dpdm_ctrl_status status)
{
	return TRAN_CALL(dev, set_dp_dm_coupler, -ENOTSUPP, status);
}
EXPORT_SYMBOL_GPL(charger_dev_set_dp_dm_coupler);

int charger_dev_get_boost_status(struct charger_device *dev)
{
	return TRAN_CALL(dev, get_boost_status, -ENOTSUPP);
}
EXPORT_SYMBOL_GPL(charger_dev_get_boost_status);

int charger_dev_soft_reset(struct charger_device *dev)
{
	return TRAN_CALL(dev, soft_reset, -EOPNOTSUPP);
}
EXPORT_SYMBOL_GPL(charger_dev_soft_reset);

int charger_dev_set_dp_dm(struct charger_device *dev, enum dpdm_ctrl_status dp,
			  enum dpdm_ctrl_status dm, bool detect)
{
	return TRAN_CALL(dev, set_dp_dm, -EOPNOTSUPP, dp, dm, detect);
}
EXPORT_SYMBOL_GPL(charger_dev_set_dp_dm);

int charger_dev_get_dp_dm(struct charger_device *dev, bool en)
{
	return TRAN_CALL(dev, get_dp_dm, -EOPNOTSUPP, en);
}
EXPORT_SYMBOL_GPL(charger_dev_get_dp_dm);

int charger_dev_i2c_trans(struct charger_device *dev, bool en)
{
	return TRAN_CALL(dev, i2c_trans, -EOPNOTSUPP, en);
}
EXPORT_SYMBOL_GPL(charger_dev_i2c_trans);

int charger_dev_init_adc(struct charger_device *dev, bool en)
{
	return TRAN_CALL(dev, init_adc, -EOPNOTSUPP, en);
}
EXPORT_SYMBOL_GPL(charger_dev_init_adc);

int charger_dev_set_pfm_mode(struct charger_device *dev, bool en)
{
	return TRAN_CALL(dev, set_pfm_mode, -EOPNOTSUPP, en);
}
EXPORT_SYMBOL_GPL(charger_dev_set_pfm_mode);

int charger_dev_is_direct_charging_vbushigerr(struct charger_device *dev, bool *state)
{
	if (!state)
		return -EINVAL;
	return TRAN_CALL(dev, is_direct_charging_vbushigerr, -ENOTSUPP, state);
}
EXPORT_SYMBOL_GPL(charger_dev_is_direct_charging_vbushigerr);

int charger_dev_is_vbushigerr(struct charger_device *dev, bool *state)
{
	if (!state)
		return -EINVAL;
	return TRAN_CALL(dev, is_vbushigerr, -ENOTSUPP, state);
}
EXPORT_SYMBOL_GPL(charger_dev_is_vbushigerr);

int charger_dev_cp_rfc_detect(struct charger_device *dev, bool *state)
{
	if (!state)
		return -EINVAL;
	return TRAN_CALL(dev, cp_rfc_detect, -ENOTSUPP, state);
}
EXPORT_SYMBOL_GPL(charger_dev_cp_rfc_detect);

int charger_dev_enable_dcp(struct charger_device *dev, bool en)
{
	return TRAN_CALL(dev, enable_dcp, -ENOTSUPP, en);
}
EXPORT_SYMBOL_GPL(charger_dev_enable_dcp);

int charger_dev_reset_ucp(struct charger_device *dev)
{
	return TRAN_CALL(dev, reset_ucp, -EOPNOTSUPP);
}
EXPORT_SYMBOL_GPL(charger_dev_reset_ucp);

int charger_dev_enable_special_function(struct charger_device *dev, int function)
{
	return TRAN_CALL(dev, enable_special_function, -EOPNOTSUPP, function);
}
EXPORT_SYMBOL_GPL(charger_dev_enable_special_function);

int charger_dev_set_ibusucp_enable(struct charger_device *dev, bool en)
{
	return TRAN_CALL(dev, set_ibusucp_enable, -EOPNOTSUPP, en);
}
EXPORT_SYMBOL_GPL(charger_dev_set_ibusucp_enable);

int charger_dev_get_vac1_status(struct charger_device *dev, bool *state)
{
	if (!state)
		return -EINVAL;
	return TRAN_CALL(dev, get_vac1_status, -EOPNOTSUPP, state);
}
EXPORT_SYMBOL_GPL(charger_dev_get_vac1_status);

int charger_dev_is_water_detected(struct charger_device *dev, bool *state)
{
	if (!state)
		return -EINVAL;
	return TRAN_CALL(dev, is_water_detected, -ENOTSUPP, state);
}
EXPORT_SYMBOL_GPL(charger_dev_is_water_detected);
