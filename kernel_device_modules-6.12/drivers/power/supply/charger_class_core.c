// SPDX-License-Identifier: GPL-2.0

/*
 * Copyright (c) 2019 MediaTek Inc.
 */

#include <linux/module.h>
#include <linux/stat.h>
#include <linux/init.h>
#include <linux/ctype.h>
#include <linux/err.h>
#include <linux/slab.h>

#include "charger_class.h"
#include "charger_class_internal.h"
#ifdef X6833B_TRAN_CHARGER
#include "charger_transsion.h"
#endif

static struct class *charger_class;

static ssize_t name_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct charger_device *chg_dev = to_charger_device(dev);

	return snprintf(buf, 20, "%s\n",
		       chg_dev->props.alias_name ?
		       chg_dev->props.alias_name : "anonymous");
}

static void charger_device_release(struct device *dev)
{
	struct charger_device *chg_dev = to_charger_device(dev);

#ifdef X6833B_TRAN_CHARGER
	cleanup_srcu_struct(&charger_to_entry(chg_dev)->calls);
#endif
	srcu_cleanup_notifier_head(&chg_dev->evt_nh);
	lockdep_unregister_key(&chg_dev->key);
	kfree(charger_to_entry(chg_dev));
}

/*
 * An X6833B primary charger may be detached while the power supply or
 * a charging algorithm is asleep in a standard callback. Use the same
 * per-device SRCU domain as the extended operations. Callers keep a
 * device reference until the operation returns.
 */
static inline int charger_call_lock(struct charger_device *dev)
{
#ifdef X6833B_TRAN_CHARGER
	return srcu_read_lock(&charger_to_entry(dev)->calls);
#else
	return 0;
#endif
}

static inline void charger_call_unlock(struct charger_device *dev, int idx)
{
#ifdef X6833B_TRAN_CHARGER
	srcu_read_unlock(&charger_to_entry(dev)->calls, idx);
#endif
}

#define CHARGER_CALL(dev, method, ...) ({				\
	struct charger_device *charger = (dev);				\
	int ret = -EOPNOTSUPP;						\
									\
	if (charger) {							\
		const struct charger_ops *ops;				\
		int idx = charger_call_lock(charger);			\
									\
		ops = READ_ONCE(charger->ops);				\
		if (ops && ops->method)					\
			ret = ops->method(charger, ##__VA_ARGS__);	\
		charger_call_unlock(charger, idx);			\
	}								\
	ret;								\
})

int charger_dev_enable(struct charger_device *chg_dev, bool en)
{
	return CHARGER_CALL(chg_dev, enable, en);
}
EXPORT_SYMBOL(charger_dev_enable);

int charger_dev_is_enabled(struct charger_device *chg_dev, bool *en)
{
	return CHARGER_CALL(chg_dev, is_enabled, en);
}
EXPORT_SYMBOL(charger_dev_is_enabled);

int charger_dev_plug_in(struct charger_device *chg_dev)
{
	return CHARGER_CALL(chg_dev, plug_in);
}
EXPORT_SYMBOL(charger_dev_plug_in);

int charger_dev_plug_out(struct charger_device *chg_dev)
{
	return CHARGER_CALL(chg_dev, plug_out);
}
EXPORT_SYMBOL(charger_dev_plug_out);

int charger_dev_do_event(struct charger_device *chg_dev, u32 event, u32 args)
{
	return CHARGER_CALL(chg_dev, event, event, args);
}
EXPORT_SYMBOL(charger_dev_do_event);

int cs_dev_do_event(struct charger_device *chg_dev, u32 event, u32 args)
{
	return CHARGER_CALL(chg_dev, event, event, args);
}
EXPORT_SYMBOL(cs_dev_do_event);

int charger_dev_enable_6pin_battery_charging(struct charger_device *chg_dev,
					     bool en)
{
	return CHARGER_CALL(chg_dev, enable_6pin_battery_charging, en);
}
EXPORT_SYMBOL(charger_dev_enable_6pin_battery_charging);

int charger_dev_set_charging_current(struct charger_device *chg_dev, u32 uA)
{
	return CHARGER_CALL(chg_dev, set_charging_current, uA);
}
EXPORT_SYMBOL(charger_dev_set_charging_current);

int charger_dev_get_charging_current(struct charger_device *chg_dev, u32 *uA)
{
	return CHARGER_CALL(chg_dev, get_charging_current, uA);
}
EXPORT_SYMBOL(charger_dev_get_charging_current);

int charger_dev_get_min_charging_current(struct charger_device *chg_dev,
					 u32 *uA)
{
	return CHARGER_CALL(chg_dev, get_min_charging_current, uA);
}
EXPORT_SYMBOL(charger_dev_get_min_charging_current);

int charger_dev_enable_chip(struct charger_device *chg_dev, bool en)
{
	return CHARGER_CALL(chg_dev, enable_chip, en);
}
EXPORT_SYMBOL(charger_dev_enable_chip);

int charger_dev_is_chip_enabled(struct charger_device *chg_dev, bool *en)
{
	return CHARGER_CALL(chg_dev, is_chip_enabled, en);
}
EXPORT_SYMBOL(charger_dev_is_chip_enabled);

int charger_dev_enable_direct_charging(struct charger_device *chg_dev, bool en)
{
	return CHARGER_CALL(chg_dev, enable_direct_charging, en);
}
EXPORT_SYMBOL(charger_dev_enable_direct_charging);

int charger_dev_kick_direct_charging_wdt(struct charger_device *chg_dev)
{
	return CHARGER_CALL(chg_dev, kick_direct_charging_wdt);
}
EXPORT_SYMBOL(charger_dev_kick_direct_charging_wdt);

int charger_dev_get_vbus(struct charger_device *chg_dev, u32 *vbus)
{
	return CHARGER_CALL(chg_dev, get_vbus_adc, vbus);
}
EXPORT_SYMBOL(charger_dev_get_vbus);

int charger_dev_get_vbat(struct charger_device *chg_dev, u32 *vbat)
{
	return CHARGER_CALL(chg_dev, get_vbat_adc, vbat);
}
EXPORT_SYMBOL(charger_dev_get_vbat);

int charger_dev_get_ibus(struct charger_device *chg_dev, u32 *ibus)
{
	return CHARGER_CALL(chg_dev, get_ibus_adc, ibus);
}
EXPORT_SYMBOL(charger_dev_get_ibus);

int charger_dev_get_ibat(struct charger_device *chg_dev, u32 *ibat)
{
	return CHARGER_CALL(chg_dev, get_ibat_adc, ibat);
}
EXPORT_SYMBOL(charger_dev_get_ibat);

int charger_cs_get_ibat(struct charger_device *chg_dev, int *ibat)
{
	return CHARGER_CALL(chg_dev, get_cs_current, ibat);
}
EXPORT_SYMBOL(charger_cs_get_ibat);

int charger_cs_init_setting(struct charger_device *chg_dev)
{
	return CHARGER_CALL(chg_dev, cs_init_setting);
}
EXPORT_SYMBOL(charger_cs_init_setting);

int charger_cs_status_control(struct charger_device *chg_dev, bool enable)
{
	return CHARGER_CALL(chg_dev, cs_status_control, enable);
}
EXPORT_SYMBOL(charger_cs_status_control);

int charger_cs_enable_lowpower(struct charger_device *chg_dev, bool enable)
{
	return CHARGER_CALL(chg_dev, cs_enable_lowpower, enable);
}
EXPORT_SYMBOL(charger_cs_enable_lowpower);

int charger_dev_get_temperature(struct charger_device *chg_dev, int *tchg_min,
		int *tchg_max)
{
	return CHARGER_CALL(chg_dev, get_tchg_adc, tchg_min, tchg_max);
}
EXPORT_SYMBOL(charger_dev_get_temperature);

int charger_dev_set_input_current(struct charger_device *chg_dev, u32 uA)
{
	return CHARGER_CALL(chg_dev, set_input_current, uA);
}
EXPORT_SYMBOL(charger_dev_set_input_current);

int charger_dev_get_input_current(struct charger_device *chg_dev, u32 *uA)
{
	return CHARGER_CALL(chg_dev, get_input_current, uA);
}
EXPORT_SYMBOL(charger_dev_get_input_current);

int charger_dev_get_min_input_current(struct charger_device *chg_dev, u32 *uA)
{
	return CHARGER_CALL(chg_dev, get_min_input_current, uA);
}
EXPORT_SYMBOL(charger_dev_get_min_input_current);

int charger_dev_set_boot_volt_times(struct charger_device *chg_dev, u32 val)
{
	return CHARGER_CALL(chg_dev, set_boot_volt_times, val);
}
EXPORT_SYMBOL(charger_dev_set_boot_volt_times);

int charger_dev_set_eoc_current(struct charger_device *chg_dev, u32 uA)
{
	/* V908 and the BSP report unsupported even after dispatching EOC. */
	CHARGER_CALL(chg_dev, set_eoc_current, uA);
	return -EOPNOTSUPP;
}
EXPORT_SYMBOL(charger_dev_set_eoc_current);

int charger_dev_get_eoc_current(struct charger_device *chg_dev, u32 *uA)
{
	return CHARGER_CALL(chg_dev, get_eoc_current, uA);
}
EXPORT_SYMBOL(charger_dev_get_eoc_current);

int charger_dev_kick_wdt(struct charger_device *chg_dev)
{
	return CHARGER_CALL(chg_dev, kick_wdt);
}
EXPORT_SYMBOL(charger_dev_kick_wdt);

int charger_dev_set_constant_voltage(struct charger_device *chg_dev, u32 uV)
{
	return CHARGER_CALL(chg_dev, set_constant_voltage, uV);
}
EXPORT_SYMBOL(charger_dev_set_constant_voltage);

int charger_dev_get_constant_voltage(struct charger_device *chg_dev, u32 *uV)
{
	return CHARGER_CALL(chg_dev, get_constant_voltage, uV);
}
EXPORT_SYMBOL(charger_dev_get_constant_voltage);

/* for mt6375 solution */
int cs_dev_check_cs_temp(struct charger_device *chg_dev)
{
	return CHARGER_CALL(chg_dev, check_cs_temp);
}
EXPORT_SYMBOL(cs_dev_check_cs_temp);

int charger_dev_dump_init_setting(struct charger_device *chg_dev)
{
	return CHARGER_CALL(chg_dev, dump_init_setting);
}
EXPORT_SYMBOL(charger_dev_dump_init_setting);

int charger_dev_dump_registers(struct charger_device *chg_dev)
{
	return CHARGER_CALL(chg_dev, dump_registers);
}
EXPORT_SYMBOL(charger_dev_dump_registers);

int charger_dev_is_charging_done(struct charger_device *chg_dev, bool *done)
{
	return CHARGER_CALL(chg_dev, is_charging_done, done);
}
EXPORT_SYMBOL(charger_dev_is_charging_done);

int cs_dev_is_charging_done(struct charger_device *chg_dev, bool *done)
{
	return CHARGER_CALL(chg_dev, is_charging_done, done);
}
EXPORT_SYMBOL(cs_dev_is_charging_done);

int cs_dev_set_cs_regVal(struct charger_device *chg_dev, int val)
{
	return CHARGER_CALL(chg_dev, set_cs_regVal, val);
}
EXPORT_SYMBOL(cs_dev_set_cs_regVal);

int charger_dev_enable_vbus_ovp(struct charger_device *chg_dev, bool en)
{
	return CHARGER_CALL(chg_dev, enable_vbus_ovp, en);
}
EXPORT_SYMBOL(charger_dev_enable_vbus_ovp);

int charger_dev_set_mivr(struct charger_device *chg_dev, u32 uV)
{
	return CHARGER_CALL(chg_dev, set_mivr, uV);
}
EXPORT_SYMBOL(charger_dev_set_mivr);

int charger_dev_get_mivr(struct charger_device *chg_dev, u32 *uV)
{
	return CHARGER_CALL(chg_dev, get_mivr, uV);
}
EXPORT_SYMBOL(charger_dev_get_mivr);

int charger_dev_enable_powerpath(struct charger_device *chg_dev, bool en)
{
	return CHARGER_CALL(chg_dev, enable_powerpath, en);
}
EXPORT_SYMBOL(charger_dev_enable_powerpath);

int charger_dev_is_powerpath_enabled(struct charger_device *chg_dev, bool *en)
{
	return CHARGER_CALL(chg_dev, is_powerpath_enabled, en);
}
EXPORT_SYMBOL(charger_dev_is_powerpath_enabled);

int charger_dev_enable_safety_timer(struct charger_device *chg_dev, bool en)
{
	return CHARGER_CALL(chg_dev, enable_safety_timer, en);
}
EXPORT_SYMBOL(charger_dev_enable_safety_timer);

int charger_dev_enable_hz(struct charger_device *chg_dev, bool en)
{
	return CHARGER_CALL(chg_dev, enable_hz, en);
}
EXPORT_SYMBOL(charger_dev_enable_hz);

int charger_dev_set_vac_ovp(struct charger_device *chg_dev, u32 uV)
{
	return CHARGER_CALL(chg_dev, set_vac_ovp, uV);
}
EXPORT_SYMBOL(charger_dev_set_vac_ovp);

int charger_dev_get_adc(struct charger_device *charger_dev,
	enum adc_channel chan, int *min, int *max)
{
	return CHARGER_CALL(charger_dev, get_adc, chan, min, max);
}
EXPORT_SYMBOL(charger_dev_get_adc);

int charger_dev_get_adc_accuracy(struct charger_device *charger_dev,
	enum adc_channel chan, int *min, int *max)
{
	return CHARGER_CALL(charger_dev, get_adc_accuracy, chan, min, max);
}
EXPORT_SYMBOL(charger_dev_get_adc_accuracy);

int charger_dev_is_safety_timer_enabled(struct charger_device *chg_dev,
					bool *en)
{
	return CHARGER_CALL(chg_dev, is_safety_timer_enabled, en);
}
EXPORT_SYMBOL(charger_dev_is_safety_timer_enabled);

int charger_dev_enable_termination(struct charger_device *chg_dev, bool en)
{
	return CHARGER_CALL(chg_dev, enable_termination, en);
}
EXPORT_SYMBOL(charger_dev_enable_termination);

int charger_dev_get_mivr_state(struct charger_device *chg_dev, bool *in_loop)
{
	return CHARGER_CALL(chg_dev, get_mivr_state, in_loop);
}
EXPORT_SYMBOL(charger_dev_get_mivr_state);

int charger_dev_send_ta_current_pattern(struct charger_device *chg_dev,
					bool is_increase)
{
	return CHARGER_CALL(chg_dev, send_ta_current_pattern, is_increase);
}
EXPORT_SYMBOL(charger_dev_send_ta_current_pattern);

int charger_dev_send_ta20_current_pattern(struct charger_device *chg_dev,
					  u32 uV)
{
	return CHARGER_CALL(chg_dev, send_ta20_current_pattern, uV);
}
EXPORT_SYMBOL(charger_dev_send_ta20_current_pattern);

int charger_dev_reset_ta(struct charger_device *chg_dev)
{
	return CHARGER_CALL(chg_dev, reset_ta);
}
EXPORT_SYMBOL(charger_dev_reset_ta);

int charger_dev_set_pe20_efficiency_table(struct charger_device *chg_dev)
{
	return CHARGER_CALL(chg_dev, set_pe20_efficiency_table);
}
EXPORT_SYMBOL(charger_dev_set_pe20_efficiency_table);

int charger_dev_enable_cable_drop_comp(struct charger_device *chg_dev, bool en)
{
	return CHARGER_CALL(chg_dev, enable_cable_drop_comp, en);
}
EXPORT_SYMBOL(charger_dev_enable_cable_drop_comp);

int charger_dev_set_direct_charging_ibusoc(struct charger_device *chg_dev,
					   u32 uA)
{
	return CHARGER_CALL(chg_dev, set_direct_charging_ibusoc, uA);
}
EXPORT_SYMBOL(charger_dev_set_direct_charging_ibusoc);

int charger_dev_set_direct_charging_vbusov(struct charger_device *chg_dev,
					   u32 uV)
{
	return CHARGER_CALL(chg_dev, set_direct_charging_vbusov, uV);
}
EXPORT_SYMBOL(charger_dev_set_direct_charging_vbusov);

int charger_dev_set_ibusocp(struct charger_device *chg_dev, u32 uA)
{
	return CHARGER_CALL(chg_dev, set_ibusocp, uA);
}
EXPORT_SYMBOL(charger_dev_set_ibusocp);

int charger_dev_set_vbusovp(struct charger_device *chg_dev, u32 uV)
{
	return CHARGER_CALL(chg_dev, set_vbusovp, uV);
}
EXPORT_SYMBOL(charger_dev_set_vbusovp);

int charger_dev_set_ibatocp(struct charger_device *chg_dev, u32 uA)
{
	return CHARGER_CALL(chg_dev, set_ibatocp, uA);
}
EXPORT_SYMBOL(charger_dev_set_ibatocp);

int charger_dev_set_vbatovp(struct charger_device *chg_dev, u32 uV)
{
	return CHARGER_CALL(chg_dev, set_vbatovp, uV);
}
EXPORT_SYMBOL(charger_dev_set_vbatovp);

int charger_dev_set_vbatovp_alarm(struct charger_device *chg_dev, u32 uV)
{
	return CHARGER_CALL(chg_dev, set_vbatovp_alarm, uV);
}
EXPORT_SYMBOL(charger_dev_set_vbatovp_alarm);

int charger_dev_reset_vbatovp_alarm(struct charger_device *chg_dev)
{
	return CHARGER_CALL(chg_dev, reset_vbatovp_alarm);
}
EXPORT_SYMBOL(charger_dev_reset_vbatovp_alarm);

int charger_dev_set_vbusovp_alarm(struct charger_device *chg_dev, u32 uV)
{
	return CHARGER_CALL(chg_dev, set_vbusovp_alarm, uV);
}
EXPORT_SYMBOL(charger_dev_set_vbusovp_alarm);

int charger_dev_reset_vbusovp_alarm(struct charger_device *chg_dev)
{
	return CHARGER_CALL(chg_dev, reset_vbusovp_alarm);
}
EXPORT_SYMBOL(charger_dev_reset_vbusovp_alarm);

int charger_dev_is_vbuslowerr(struct charger_device *chg_dev, bool *err)
{
	return CHARGER_CALL(chg_dev, is_vbuslowerr, err);
}
EXPORT_SYMBOL(charger_dev_is_vbuslowerr);

int charger_dev_init_chip(struct charger_device *chg_dev)
{
	return CHARGER_CALL(chg_dev, init_chip);
}
EXPORT_SYMBOL(charger_dev_init_chip);

int charger_dev_enable_auto_trans(struct charger_device *chg_dev, bool en)
{
	return CHARGER_CALL(chg_dev, enable_auto_trans, en);
}
EXPORT_SYMBOL(charger_dev_enable_auto_trans);

int charger_dev_set_auto_trans(struct charger_device *chg_dev, u32 uV, bool en)
{
	return CHARGER_CALL(chg_dev, set_auto_trans, uV, en);
}
EXPORT_SYMBOL(charger_dev_set_auto_trans);

int charger_dev_set_operation_mode(struct charger_device *chg_dev, bool div2)
{
	return CHARGER_CALL(chg_dev, set_operation_mode, div2);
}
EXPORT_SYMBOL(charger_dev_set_operation_mode);

int charger_dev_enable_chg_type_det(struct charger_device *chg_dev, bool en)
{
	return CHARGER_CALL(chg_dev, enable_chg_type_det, en);
}
EXPORT_SYMBOL(charger_dev_enable_chg_type_det);

int charger_dev_enable_otg(struct charger_device *chg_dev, bool en)
{
	return CHARGER_CALL(chg_dev, enable_otg, en);
}
EXPORT_SYMBOL(charger_dev_enable_otg);

int charger_dev_enable_discharge(struct charger_device *chg_dev, bool en)
{
	return CHARGER_CALL(chg_dev, enable_discharge, en);
}
EXPORT_SYMBOL(charger_dev_enable_discharge);

int charger_dev_set_boost_current_limit(struct charger_device *chg_dev, u32 uA)
{
	return CHARGER_CALL(chg_dev, set_boost_current_limit, uA);
}
EXPORT_SYMBOL(charger_dev_set_boost_current_limit);

int charger_dev_get_zcv(struct charger_device *chg_dev, u32 *uV)
{
	return CHARGER_CALL(chg_dev, get_zcv, uV);
}
EXPORT_SYMBOL(charger_dev_get_zcv);

int charger_dev_run_aicl(struct charger_device *chg_dev, u32 *uA)
{
	return CHARGER_CALL(chg_dev, run_aicl, uA);
}
EXPORT_SYMBOL(charger_dev_run_aicl);

int charger_dev_reset_eoc_state(struct charger_device *chg_dev)
{
	return CHARGER_CALL(chg_dev, reset_eoc_state);
}
EXPORT_SYMBOL(charger_dev_reset_eoc_state);

int charger_dev_safety_check(struct charger_device *chg_dev, u32 polling_ieoc)
{
	return CHARGER_CALL(chg_dev, safety_check, polling_ieoc);
}
EXPORT_SYMBOL(charger_dev_safety_check);

int charger_dev_notify(struct charger_device *chg_dev, int event)
{
	return srcu_notifier_call_chain(
		&chg_dev->evt_nh, event, &chg_dev->noti);
}
EXPORT_SYMBOL(charger_dev_notify);

int charger_dev_enable_usbid(struct charger_device *charger_dev, bool en)
{
	return CHARGER_CALL(charger_dev, enable_usbid, en);
}
EXPORT_SYMBOL(charger_dev_enable_usbid);

int charger_dev_set_usbid_rup(struct charger_device *charger_dev, u32 rup)
{
	return CHARGER_CALL(charger_dev, set_usbid_rup, rup);
}
EXPORT_SYMBOL(charger_dev_set_usbid_rup);

int charger_dev_set_usbid_src_ton(struct charger_device *charger_dev,
				  u32 src_ton)
{
	return CHARGER_CALL(charger_dev, set_usbid_src_ton, src_ton);
}
EXPORT_SYMBOL(charger_dev_set_usbid_src_ton);

int charger_dev_enable_usbid_floating(struct charger_device *charger_dev,
				      bool en)
{
	return CHARGER_CALL(charger_dev, enable_usbid_floating, en);
}
EXPORT_SYMBOL(charger_dev_enable_usbid_floating);

int charger_dev_enable_force_typec_otp(struct charger_device *charger_dev,
				       bool en)
{
	return CHARGER_CALL(charger_dev, enable_force_typec_otp, en);
}
EXPORT_SYMBOL(charger_dev_enable_force_typec_otp);

int charger_dev_get_ctd_dischg_status(struct charger_device *charger_dev,
				      u8 *status)
{
	return CHARGER_CALL(charger_dev, get_ctd_dischg_status, status);
}
EXPORT_SYMBOL(charger_dev_get_ctd_dischg_status);

int charger_dev_enable_hidden_mode(struct charger_device *charger_dev, bool en)
{
	return CHARGER_CALL(charger_dev, enable_hidden_mode, en);
}
EXPORT_SYMBOL(charger_dev_enable_hidden_mode);

int charger_dev_set_property(struct charger_device *charger_dev,
			     enum charger_property prop,
			     union charger_propval *val)
{
	return CHARGER_CALL(charger_dev, set_property, prop, val);
}
EXPORT_SYMBOL(charger_dev_set_property);

int charger_dev_get_property(struct charger_device *charger_dev,
			     enum charger_property prop,
			     union charger_propval *val)
{
	return CHARGER_CALL(charger_dev, get_property, prop, val);
}
EXPORT_SYMBOL(charger_dev_get_property);

static DEVICE_ATTR_RO(name);

static struct attribute *charger_class_attrs[] = {
	&dev_attr_name.attr,
	NULL,
};

static const struct attribute_group charger_group = {
	.attrs = charger_class_attrs,
};

static const struct attribute_group *charger_groups[] = {
	&charger_group,
	NULL,
};

int register_charger_device_notifier(struct charger_device *chg_dev,
				struct notifier_block *nb)
{
	int ret;

	ret = srcu_notifier_chain_register(&chg_dev->evt_nh, nb);
	return ret;
}
EXPORT_SYMBOL(register_charger_device_notifier);

int unregister_charger_device_notifier(struct charger_device *chg_dev,
				struct notifier_block *nb)
{
	return srcu_notifier_chain_unregister(&chg_dev->evt_nh, nb);
}
EXPORT_SYMBOL(unregister_charger_device_notifier);

static struct charger_device *
charger_register(const char *name, struct device *parent, void *devdata,
		 const struct charger_ops *ops, const struct charger_properties *props,
		 const struct tran_charger_ops *extra)
{
	struct charger_entry *entry;
	struct charger_device *chg_dev;
	struct srcu_notifier_head *head;
	int rc;

	pr_debug("%s: name=%s\n", __func__, name);
	if (!name || !*name)
		return ERR_PTR(-EINVAL);
	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry)
		return ERR_PTR(-ENOMEM);
	chg_dev = &entry->charger;
#ifdef X6833B_TRAN_CHARGER
	rc = init_srcu_struct(&entry->calls);
	if (rc) {
		kfree(entry);
		return ERR_PTR(rc);
	}
	RCU_INIT_POINTER(entry->extra, extra);
#endif

	head = &chg_dev->evt_nh;
	srcu_init_notifier_head(head);
	/* Rename srcu's lock to avoid LockProve warning */
	lockdep_register_key(&chg_dev->key);
	lockdep_init_map(&(&head->srcu)->dep_map, name, &chg_dev->key, 0);
	mutex_init(&chg_dev->ops_lock);
	device_initialize(&chg_dev->dev);
	chg_dev->dev.class = charger_class;
	chg_dev->dev.parent = parent;
	chg_dev->dev.release = charger_device_release;
	rc = dev_set_name(&chg_dev->dev, "%s", name);
	if (rc)
		goto put;
	dev_set_drvdata(&chg_dev->dev, devdata);

	/* Copy properties */
	if (props) {
		memcpy(&chg_dev->props, props,
		       sizeof(struct charger_properties));
	}
	chg_dev->ops = ops;
	rc = device_add(&chg_dev->dev);
	if (rc)
		goto put;
	return chg_dev;
put:
	put_device(&chg_dev->dev);
	return ERR_PTR(rc);
}

struct charger_device *
charger_device_register(const char *name, struct device *parent, void *devdata,
			const struct charger_ops *ops, const struct charger_properties *props)
{
	return charger_register(name, parent, devdata, ops, props, NULL);
}
EXPORT_SYMBOL(charger_device_register);

#ifdef X6833B_TRAN_CHARGER
struct charger_device *
tran_charger_device_register(const char *name, struct device *parent, void *data,
			     const struct charger_ops *ops, const struct charger_properties *props,
			     const struct tran_charger_ops *extra)
{
	if (!ops || !extra)
		return ERR_PTR(-EINVAL);
	return charger_register(name, parent, data, ops, props, extra);
}
EXPORT_SYMBOL_GPL(tran_charger_device_register);
#endif

/**
 * charger_device_unregister - unregisters a switching charger device
 * object.
 * @charger_dev: the switching charger device object to be unregistered
 * and freed.
 *
 * Unregisters a previously registered via charger_device_register object.
 */
void charger_device_unregister(struct charger_device *chg_dev)
{
	if (!chg_dev)
		return;

	mutex_lock(&chg_dev->ops_lock);
	WRITE_ONCE(chg_dev->ops, NULL);
#ifdef X6833B_TRAN_CHARGER
	rcu_assign_pointer(charger_to_entry(chg_dev)->extra, NULL);
#endif
	mutex_unlock(&chg_dev->ops_lock);
#ifdef X6833B_TRAN_CHARGER
	/* Let all sleeping operations finish before the provider leaves. */
	synchronize_srcu(&charger_to_entry(chg_dev)->calls);
	dev_set_drvdata(&chg_dev->dev, NULL);
#endif
	device_unregister(&chg_dev->dev);
}
EXPORT_SYMBOL(charger_device_unregister);


static int charger_match_device_by_name(struct device *dev,
	const void *data)
{
	const char *name = data;

	return strcmp(dev_name(dev), name) == 0;
}

struct charger_device *get_charger_by_name(const char *name)
{
	struct device *dev;

	if (!name)
		return (struct charger_device *)NULL;
	dev = class_find_device(charger_class, NULL, name,
				charger_match_device_by_name);

	return dev ? to_charger_device(dev) : NULL;

}
EXPORT_SYMBOL(get_charger_by_name);

static void __exit charger_class_exit(void)
{
	class_destroy(charger_class);
}

static int __init charger_class_init(void)
{
	charger_class = class_create("switching_charger");
	if (IS_ERR(charger_class)) {
		pr_notice("Unable to create charger class; errno = %ld\n",
			PTR_ERR(charger_class));
		return PTR_ERR(charger_class);
	}
	charger_class->dev_groups = charger_groups;
	return 0;
}

module_init(charger_class_init);
module_exit(charger_class_exit);

MODULE_DESCRIPTION("Switching Charger Class Device");
MODULE_AUTHOR("Patrick Chang <patrick_chang@richtek.com>");
MODULE_VERSION("1.0.0_G");
MODULE_LICENSE("GPL");
