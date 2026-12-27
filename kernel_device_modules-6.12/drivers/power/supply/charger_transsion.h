/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (c) 2023 Transsion Inc.
 * Operations adapted from tc_charger_class.h (GT30, blob 918442adb6207360769338b1a58773a171814294).
 * V908 reports OTG fault as event 16. Event 13 already means DPDM OVP in this BSP.
 */
#ifndef _X6833B_CHARGER_TRANSSION_H
#define _X6833B_CHARGER_TRANSSION_H

#include "charger_class.h"

#define CHARGER_DEV_NOTIFY_OTG_FAULT 16

enum dpdm_ctrl_status {
	DPDM_CTRL_HZ,
	DPDM_CTRL_0V,
	DPDM_CTRL_0_6V,
	DPDM_CTRL_3_3V,
	DPDM_CTRL_DP_HZ_DM_HZ,
	DPDM_CTRL_DP_0_6_DM_HZ,
	DPDM_CTRL_DP_3_3_DM_0_6,
};

/* Optional operations belong to the registering driver, just like charger_ops. */
struct tran_charger_ops {
	int (*get_termination_status)(struct charger_device *dev);
	int (*get_aicr_state)(struct charger_device *dev, bool *state);
	int (*set_run_spec)(struct charger_device *dev, u32 value);
	int (*set_boost_voltage)(struct charger_device *dev, u32 value);
	int (*set_ircmp)(struct charger_device *dev, u32 value);
	int (*set_ivcmp)(struct charger_device *dev, u32 value);
	int (*set_ffc_sw_eoc)(struct charger_device *dev, bool en);
	int (*set_dp_0_6_v)(struct charger_device *dev);
	int (*set_dp_3_0_v)(struct charger_device *dev, bool en);
	int (*set_dm_0_6_v)(struct charger_device *dev);
	int (*set_dm_dp_dm_recover)(struct charger_device *dev);
	int (*set_tc30_gpio_enable)(struct charger_device *dev, bool en);
	int (*set_dp)(struct charger_device *dev, enum dpdm_ctrl_status status);
	int (*set_dm)(struct charger_device *dev, enum dpdm_ctrl_status status);
	int (*set_dp_dm_coupler)(struct charger_device *dev, enum dpdm_ctrl_status status);
	int (*get_boost_status)(struct charger_device *dev);
	int (*soft_reset)(struct charger_device *dev);
	int (*set_dp_dm)(struct charger_device *dev, enum dpdm_ctrl_status dp,
			 enum dpdm_ctrl_status dm, bool detect);
	int (*get_dp_dm)(struct charger_device *dev, bool en);
	int (*i2c_trans)(struct charger_device *dev, bool en);
	int (*init_adc)(struct charger_device *dev, bool en);
	int (*set_pfm_mode)(struct charger_device *dev, bool en);
	int (*is_direct_charging_vbushigerr)(struct charger_device *dev, bool *state);
	int (*is_vbushigerr)(struct charger_device *dev, bool *state);
	int (*cp_rfc_detect)(struct charger_device *dev, bool *state);
	int (*enable_dcp)(struct charger_device *dev, bool en);
	int (*reset_ucp)(struct charger_device *dev);
	int (*enable_special_function)(struct charger_device *dev, int function);
	int (*set_ibusucp_enable)(struct charger_device *dev, bool en);
	int (*get_vac1_status)(struct charger_device *dev, bool *state);
	int (*is_water_detected)(struct charger_device *dev, bool *state);
};

struct charger_device *
tran_charger_device_register(const char *name, struct device *parent, void *data,
			     const struct charger_ops *ops, const struct charger_properties *props,
			     const struct tran_charger_ops *extra);

int charger_dev_get_termination_status(struct charger_device *dev);
int charger_dev_get_aicr_state(struct charger_device *dev, bool *state);
int charger_dev_set_run_spec(struct charger_device *dev, u32 value);
int charger_dev_set_boost_voltage(struct charger_device *dev, u32 value);
int charger_dev_set_ircmp(struct charger_device *dev, u32 value);
int charger_dev_set_ivcmp(struct charger_device *dev, u32 value);
int charger_dev_set_ffc_sw_eoc(struct charger_device *dev, bool en);
int charger_dev_set_dp_0_6_v(struct charger_device *dev);
int charger_dev_set_dp_3_0_v(struct charger_device *dev, bool en);
int charger_dev_set_dm_0_6_v(struct charger_device *dev);
int charger_dev_set_dm_dp_dm_recover(struct charger_device *dev);
int charger_dev_set_tc30_gpio_enable(struct charger_device *dev, bool en);
int charger_dev_set_dp(struct charger_device *dev, enum dpdm_ctrl_status status);
int charger_dev_set_dm(struct charger_device *dev, enum dpdm_ctrl_status status);
int charger_dev_set_dp_dm_coupler(struct charger_device *dev, enum dpdm_ctrl_status status);
int charger_dev_get_boost_status(struct charger_device *dev);
int charger_dev_soft_reset(struct charger_device *dev);
int charger_dev_set_dp_dm(struct charger_device *dev, enum dpdm_ctrl_status dp,
			  enum dpdm_ctrl_status dm, bool detect);
int charger_dev_get_dp_dm(struct charger_device *dev, bool en);
int charger_dev_i2c_trans(struct charger_device *dev, bool en);
int charger_dev_init_adc(struct charger_device *dev, bool en);
int charger_dev_set_pfm_mode(struct charger_device *dev, bool en);
int charger_dev_is_direct_charging_vbushigerr(struct charger_device *dev, bool *state);
int charger_dev_is_vbushigerr(struct charger_device *dev, bool *state);
int charger_dev_cp_rfc_detect(struct charger_device *dev, bool *state);
int charger_dev_enable_dcp(struct charger_device *dev, bool en);
int charger_dev_reset_ucp(struct charger_device *dev);
int charger_dev_enable_special_function(struct charger_device *dev, int function);
int charger_dev_set_ibusucp_enable(struct charger_device *dev, bool en);
int charger_dev_get_vac1_status(struct charger_device *dev, bool *state);
int charger_dev_is_water_detected(struct charger_device *dev, bool *state);

#endif
