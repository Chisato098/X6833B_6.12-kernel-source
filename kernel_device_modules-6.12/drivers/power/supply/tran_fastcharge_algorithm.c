// SPDX-License-Identifier: GPL-2.0-only
/* Shared implementation of two genuine charger algorithms, not two aliases
 * for the voltage helper. Class operations/settings, policy, owned USB, checked
 * programming/reset, monitoring, full/recharge, unplug and PM live here.
 */
#include <linux/atomic.h>
#include <linux/device.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include "charger_class.h"
#include "mtk_charger_algorithm_class.h"
#include "tran_auto_test.h"
#include "tran_chg.h"
#include "tran_fastcharge_algorithm.h"
#include "tran_usb_owner.h"

struct tran_fc_algorithm {
	struct device *dev;
	struct chg_alg_device *alg;
	struct charger_device *primary, *secondary, *dpdm;
	struct mutex lock;
	struct delayed_work monitor;
	struct tran_fc_voltage voltage;
	struct tran_usb_lease lease;
	struct chg_limit_setting settings;
	enum tran_fc_protocol protocol;
	atomic_t canceled;
	u32 target_uv, input_ua, charge_ua, secondary_ua, cv_uv, mivr_uv, hv_mivr_uv;
	u32 stop_soc, start_soc, eoc_ua, vbat_threshold_uv, timeout_ms;
	int boundaries[6];
	unsigned long deadline;
	int state, error, cleanup_error, log_level, reference_vbat;
	bool settings_valid, ready, stopping, suspended, voltage_initialized;
};
static int status(int ret) { return ret > 0 ? -EIO : ret; }
static void first_error(int *first, int ret) { if (!*first) *first = status(ret); }
static struct tran_fc_algorithm *to_fc(struct chg_alg_device *alg)
{
	return dev_get_drvdata(&alg->dev);
}

/* Missing controller/OVP/bypass permission is rejected by the USB guard; this
 * local check additionally clamps every programmed current/CV against real
 * JEITA/PCB/gauge/factory data before and during voltage negotiation.
 */
static int limits_locked(struct tran_fc_algorithm *f, struct tran_charge_limits *limits)
{
	struct tran_charge_state state;
	struct tran_factory_state factory;
	struct tran_charge_request request = { };
	int band = 0, temperature, ret;
	if (!f->ready || f->stopping || f->suspended || atomic_read(&f->canceled)) return -ECANCELED;
	if (!f->settings_valid) return -EAGAIN;
	ret = tran_charge_read_state(&state);
	if (!ret) ret = tran_factory_read(&factory);
	if (ret) return ret;
	if (!state.online || !state.dcp || state.otg_active || factory.stop || factory.quick_back ||
	    state.soc < f->start_soc || state.soc >= f->stop_soc ||
	    state.voltage_uv < f->vbat_threshold_uv) return -EPERM;
	temperature = state.temperature_decicelsius;
	while (band < 6 && temperature >= f->boundaries[band]) band++;
	request.jeita_band = band;
	request.family = 0;
	request.input_ua = f->settings.input_current_limit1 < 0 ? f->input_ua :
		min_t(u32, f->input_ua, f->settings.input_current_limit1);
	request.charge_ua = f->settings.charging_current_limit1 < 0 ? f->charge_ua :
		min_t(u32, f->charge_ua, f->settings.charging_current_limit1);
	request.cv_uv = min_t(u32, f->cv_uv, f->settings.cv);
	request.pcb_temperature = state.pcb_temperature;
	ret = set_jeita_charging_current(&request, limits);
	if (!ret && !limits->enable) ret = -EPERM;
	return ret;
}
static int voltage_policy(void *data, unsigned int target_uv)
{
	struct tran_fc_algorithm *f = data;
	struct tran_charge_limits limits;
	int ret = limits_locked(f, &limits);
	if (!ret) ret = tran_usb_check(&f->lease, target_uv, limits.input_ua);
	return ret;
}

/* Caller holds lock. Always retire the lease; USB keeps an uncertain/high-voltage
 * route isolated. Cleanup never silently re-enables either charger/provider.
 */
static int stop_locked(struct tran_fc_algorithm *f, bool done)
{
	int ret = 0;
	if (!f->lease.generation && !f->voltage.engaged) {
		f->state = done ? ALG_DONE : ALG_NOT_READY;
		return 0;
	}
	first_error(&ret, charger_dev_enable(f->primary, false));
	if (f->secondary) first_error(&ret, charger_dev_enable(f->secondary, false));
	first_error(&ret, charger_dev_enable_6pin_battery_charging(f->primary, false));
	first_error(&ret, tran_fc_voltage_reset(&f->voltage));
	first_error(&ret, charger_dev_set_mivr(f->primary, f->mivr_uv));
	if (f->secondary) first_error(&ret, charger_dev_set_mivr(f->secondary, f->mivr_uv));
	if (f->lease.generation) first_error(&ret, tran_usb_release(&f->lease));
	f->cleanup_error = ret;
	f->state = ret ? ALG_INIT_FAIL : (done ? ALG_DONE : ALG_NOT_READY);
	return ret;
}

static int program_locked(struct tran_fc_algorithm *f, const struct tran_charge_limits *limits, bool enable)
{
	u32 min_input, min_charge, secondary_ua;
	int ret = status(charger_dev_get_min_input_current(f->primary, &min_input));
	if (!ret) ret = status(charger_dev_get_min_charging_current(f->primary, &min_charge));
	if (!ret && (limits->input_ua < min_input || limits->charge_ua < min_charge)) ret = -ERANGE;
	if (!ret) ret = status(charger_dev_set_constant_voltage(f->primary, limits->cv_uv));
	if (!ret) ret = status(charger_dev_set_input_current(f->primary, limits->input_ua));
	if (!ret) ret = status(charger_dev_set_charging_current(f->primary, limits->charge_ua));
	if (!ret) ret = status(charger_dev_set_eoc_current(f->primary, f->eoc_ua));
	if (!ret) ret = status(charger_dev_enable_termination(f->primary, !f->secondary));
	if (!ret) ret = status(charger_dev_enable_6pin_battery_charging(f->primary, f->settings.vbat_mon_en));
	if (!ret) ret = status(charger_dev_set_mivr(f->primary, enable ? f->hv_mivr_uv : f->mivr_uv));
	if (!ret && f->secondary) {
		secondary_ua = f->settings.charging_current_limit2 < 0 ? f->secondary_ua :
			min_t(u32, f->secondary_ua, f->settings.charging_current_limit2);
		secondary_ua = min(secondary_ua, limits->charge_ua);
		ret = status(charger_dev_get_min_charging_current(f->secondary, &min_charge));
		if (!ret && secondary_ua < min_charge) ret = -ERANGE;
		if (!ret) ret = status(charger_dev_set_charging_current(f->secondary, secondary_ua));
		if (!ret) ret = status(charger_dev_set_input_current(f->secondary,
			f->settings.input_current_limit2 < 0 ? limits->input_ua :
			min_t(u32, limits->input_ua, f->settings.input_current_limit2)));
		if (!ret) ret = status(charger_dev_set_constant_voltage(f->secondary, limits->cv_uv));
		if (!ret) ret = status(charger_dev_set_mivr(f->secondary, enable ? f->hv_mivr_uv : f->mivr_uv));
		if (!ret) ret = status(charger_dev_enable_termination(f->secondary, true));
		if (!ret && enable) ret = status(charger_dev_enable(f->secondary, true));
	}
	if (!ret && enable) ret = status(charger_dev_enable(f->primary, true));
	return ret;
}

static int init_algo(struct chg_alg_device *alg)
{
	struct tran_fc_algorithm *f = to_fc(alg);
	int ret;
	mutex_lock(&f->lock);
	ret = f->ready && !f->stopping ? 0 : -ENODEV;
	if (!ret && f->state != ALG_RUNNING) f->state = ALG_NOT_READY;
	mutex_unlock(&f->lock); return ret;
}
static int is_ready(struct chg_alg_device *alg)
{
	struct tran_fc_algorithm *f = to_fc(alg);
	struct tran_charge_limits limits;
	int state;
	mutex_lock(&f->lock);
	state = f->state;
	if (state != ALG_RUNNING && state != ALG_DONE && state != ALG_INIT_FAIL)
		state = limits_locked(f, &limits) ? ALG_NOT_READY : ALG_READY;
	mutex_unlock(&f->lock); return state;
}
static bool is_running(struct chg_alg_device *alg)
{
	struct tran_fc_algorithm *f = to_fc(alg);
	return READ_ONCE(f->state) == ALG_RUNNING;
}
static int start_algo(struct chg_alg_device *alg)
{
	struct tran_fc_algorithm *f = to_fc(alg);
	struct tran_charge_limits limits;
	enum tran_usb_path path = f->protocol == TRAN_FC_HVDCP20 ? TRAN_USB_HVDCP20 : TRAN_USB_TC30;
	int ret;
	mutex_lock(&f->lock);
	if (f->state == ALG_INIT_FAIL || f->state == ALG_DONE) { ret = -EAGAIN; goto out; }
	ret = limits_locked(f, &limits);
	if (ret) goto failed;
	if (f->state == ALG_RUNNING) {
		ret = voltage_policy(f, f->target_uv);
		if (!ret) ret = program_locked(f, &limits, true);
		if (ret) goto failed;
		goto out;
	}
	ret = tran_usb_claim(f->dev, path, f->target_uv, limits.input_ua, &f->lease);
	if (ret) goto failed;
	f->state = ALG_TA_CHECKING;
	ret = status(charger_dev_enable(f->primary, false));
	if (!ret && f->secondary) ret = status(charger_dev_enable(f->secondary, false));
	if (!ret) ret = program_locked(f, &limits, false);
	if (!ret) ret = tran_fc_voltage_request(&f->voltage, f->protocol);
	if (!ret) ret = voltage_policy(f, f->target_uv);
	if (!ret) ret = program_locked(f, &limits, true);
	if (ret) goto failed;
	f->state = ALG_RUNNING; f->error = f->cleanup_error = 0;
	f->deadline = jiffies + msecs_to_jiffies(f->timeout_ms);
	mod_delayed_work(system_wq, &f->monitor, msecs_to_jiffies(1000));
	goto out;
failed:
	f->error = ret;
	stop_locked(f, false);
out:
	mutex_unlock(&f->lock); return ret;
}
static int stop_algo(struct chg_alg_device *alg)
{
	struct tran_fc_algorithm *f = to_fc(alg);
	int ret;
	atomic_set(&f->canceled, 1); tran_fc_voltage_cancel(&f->voltage);
	mutex_lock(&f->lock); ret = stop_locked(f, false); mutex_unlock(&f->lock);
	cancel_delayed_work_sync(&f->monitor);
	return ret;
}
static int plugout_reset(struct chg_alg_device *alg)
{
	struct tran_fc_algorithm *f = to_fc(alg);
	int ret = stop_algo(alg);
	if (!ret) {
		mutex_lock(&f->lock); f->state = ALG_NOT_READY; f->error = 0; f->settings_valid = false; mutex_unlock(&f->lock);
	}
	return ret;
}
static int notify(struct chg_alg_device *alg, struct chg_alg_notify *event)
{
	struct tran_fc_algorithm *f = to_fc(alg);
	int ret;
	if (!event || event->evt < 0 || event->evt >= EVT_MAX) return -EINVAL;
	if (event->evt == EVT_PLUG_IN || event->evt == EVT_RECHARGE) {
		mutex_lock(&f->lock);
		ret = f->stopping || f->suspended || f->cleanup_error ? -EIO :
			(f->lease.generation || f->voltage.engaged ? -EBUSY : 0);
		if (!ret) { atomic_set(&f->canceled, 0); f->state = ALG_NOT_READY; }
		mutex_unlock(&f->lock); return ret;
	}
	if (event->evt == EVT_FULL) {
		ret = stop_algo(alg);
		mutex_lock(&f->lock); if (!ret) f->state = ALG_DONE; mutex_unlock(&f->lock);
		return ret;
	}
	return plugout_reset(alg);
}
static int get_prop(struct chg_alg_device *alg, enum chg_alg_props prop, int *value)
{
	struct tran_fc_algorithm *f = to_fc(alg);
	int ret = 0;
	if (!value) return -EINVAL;
	mutex_lock(&f->lock);
	switch (prop) {
	case ALG_MAX_VBUS: *value = f->target_uv; break;
	case ALG_LOG_LEVEL: *value = f->log_level; break;
	case ALG_REF_VBAT: *value = f->reference_vbat; break;
	default: ret = -EOPNOTSUPP;
	}
	mutex_unlock(&f->lock); return ret;
}
static int set_prop(struct chg_alg_device *alg, enum chg_alg_props prop, int value)
{
	struct tran_fc_algorithm *f = to_fc(alg);
	int ret = 0;
	mutex_lock(&f->lock);
	if (prop == ALG_LOG_LEVEL && value >= 0 && value <= 3) f->log_level = value;
	else if (prop == ALG_REF_VBAT && value >= 0 && value <= 5000000) f->reference_vbat = value;
	else ret = -EINVAL;
	mutex_unlock(&f->lock); return ret;
}
static int set_limits(struct chg_alg_device *alg, struct chg_limit_setting *settings)
{
	struct tran_fc_algorithm *f = to_fc(alg);
	if (!settings || settings->cv <= 0 || settings->input_current_limit1 < -1 ||
	    settings->input_current_limit2 < -1 || settings->charging_current_limit1 < -1 ||
	    settings->charging_current_limit2 < -1) return -EINVAL;
	mutex_lock(&f->lock);
	if (f->stopping) { mutex_unlock(&f->lock); return -ENODEV; }
	f->settings = *settings; f->settings_valid = true;
	mutex_unlock(&f->lock); return 0;
}
static const struct chg_alg_ops algorithm_ops = {
	.init_algo = init_algo, .is_algo_ready = is_ready, .start_algo = start_algo,
	.is_algo_running = is_running, .plugout_reset = plugout_reset, .stop_algo = stop_algo,
	.notifier_call = notify, .get_prop = get_prop, .set_prop = set_prop, .set_current_limit = set_limits,
};

static void monitor_work(struct work_struct *work)
{
	struct tran_fc_algorithm *f = container_of(to_delayed_work(work), struct tran_fc_algorithm, monitor);
	struct tran_charge_limits limits;
	u32 vbus = 0, delta;
	bool full = false;
	int ret;
	mutex_lock(&f->lock);
	if (f->stopping || f->suspended || f->state != ALG_RUNNING) goto out;
	ret = time_after_eq(jiffies, f->deadline) ? -ETIMEDOUT : limits_locked(f, &limits);
	if (!ret) ret = voltage_policy(f, f->target_uv);
	if (!ret) ret = status(charger_dev_kick_wdt(f->primary));
	if (!ret) ret = status(charger_dev_get_vbus(f->primary, &vbus));
	delta = vbus > f->target_uv ? vbus - f->target_uv : f->target_uv - vbus;
	if (!ret && delta >= 1000000) ret = -ERANGE;
	if (!ret) ret = status(charger_dev_is_charging_done(f->secondary ?: f->primary, &full));
	if (!ret && !full) ret = program_locked(f, &limits, true);
	if (ret || full) {
		f->error = ret; atomic_set(&f->canceled, 1);
		stop_locked(f, full);
	} else mod_delayed_work(system_wq, &f->monitor, msecs_to_jiffies(1000));
out:
	mutex_unlock(&f->lock);
}

static void put_charger(void *data) { put_device(&((struct charger_device *)data)->dev); }
static void algorithm_stop(void *data)
{
	struct tran_fc_algorithm *f = data;
	atomic_set(&f->canceled, 1);
	if (f->voltage_initialized) tran_fc_voltage_cancel(&f->voltage);
	mutex_lock(&f->lock); f->stopping = true; f->ready = false;
	if (f->voltage_initialized) stop_locked(f, false);
	mutex_unlock(&f->lock);
	if (f->alg) { chg_alg_device_unregister(f->alg); f->alg = NULL; }
	cancel_delayed_work_sync(&f->monitor);
	if (f->voltage_initialized) { tran_fc_voltage_exit(&f->voltage); f->voltage_initialized = false; }
}
int tran_fc_algorithm_probe(struct platform_device *pdev, enum tran_fc_protocol protocol)
{
	struct device_node *node = pdev->dev.of_node;
	struct tran_fc_algorithm *f;
	const char *name = protocol == TRAN_FC_HVDCP20 ? "hvdcp20" : "tc30";
	u32 boundaries[6], config;
	struct chg_alg_properties props = { .alias_name = name };
	int i, ret;
	if (!of_property_read_bool(node, "transsion,experimental-port")) return -EPERM;
	if (protocol != TRAN_FC_HVDCP20 && protocol != TRAN_FC_TC30) return -EINVAL;
	f = devm_kzalloc(&pdev->dev, sizeof(*f), GFP_KERNEL); if (!f) return -ENOMEM;
	f->dev = &pdev->dev; f->protocol = protocol;
	f->target_uv = protocol == TRAN_FC_HVDCP20 ? 9000000 : 7500000;
	f->state = ALG_NOT_READY;
	mutex_init(&f->lock); INIT_DELAYED_WORK(&f->monitor, monitor_work);
#define FC_READ(name, field) do { ret = of_property_read_u32(node, name, &field); if (ret) return ret; } while (0)
	FC_READ("sc_input_current", f->input_ua); FC_READ("sc_charger_current", f->charge_ua);
	FC_READ("transsion,battery-cv-uv", f->cv_uv); FC_READ("min_charger_voltage", f->mivr_uv);
	FC_READ("transsion,hv-mivr-uv", f->hv_mivr_uv);
	FC_READ("ta_start_battery_soc", f->start_soc); FC_READ("ta_stop_battery_soc", f->stop_soc);
	FC_READ("dual_polling_ieoc", f->eoc_ua); FC_READ("vbat_threshold", f->vbat_threshold_uv);
	FC_READ("transsion,session-timeout-ms", f->timeout_ms); FC_READ("transsion,charger-configuration", config);
#undef FC_READ
	if (!f->input_ua || f->input_ua > INT_MAX || !f->charge_ua || f->charge_ua > INT_MAX ||
	    f->cv_uv < 3500000 || f->cv_uv > 5000000 || f->mivr_uv < 3500000 || f->mivr_uv >= 5000000 ||
	    f->hv_mivr_uv < f->mivr_uv || f->hv_mivr_uv >= f->target_uv ||
	    f->start_soc >= f->stop_soc || f->stop_soc > 100 || !f->eoc_ua || f->eoc_ua > f->charge_ua ||
	    f->vbat_threshold_uv < 2500000 || f->vbat_threshold_uv > f->cv_uv ||
	    f->timeout_ms < 1000 || f->timeout_ms > 86400000 || config > DUAL_CHARGERS_IN_SERIES) return -ERANGE;
	ret = of_property_read_u32_array(node, "transsion,jeita-boundaries-decicelsius", boundaries, 6);
	if (ret) return ret;
	for (i = 0; i < 6; i++) {
		f->boundaries[i] = (s32)boundaries[i];
		if (f->boundaries[i] < -600 || f->boundaries[i] > 1200 ||
		    (i && f->boundaries[i] < f->boundaries[i - 1])) return -ERANGE;
	}
	f->primary = get_charger_by_name("primary_chg"); if (!f->primary) return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(f->dev, put_charger, f->primary); if (ret) return ret;
	f->dpdm = get_charger_by_name("primary_dvchg");
	if (f->dpdm) { ret = devm_add_action_or_reset(f->dev, put_charger, f->dpdm); if (ret) return ret; }
	if (config == DUAL_CHARGERS_IN_SERIES) {
		ret = of_property_read_u32(node, "dcs_chg2_charger_current", &f->secondary_ua);
		if (ret || !f->secondary_ua || f->secondary_ua > f->charge_ua) return ret ?: -ERANGE;
		f->secondary = get_charger_by_name("secondary_chg"); if (!f->secondary) return -EPROBE_DEFER;
		ret = devm_add_action_or_reset(f->dev, put_charger, f->secondary); if (ret) return ret;
	}
	ret = tran_fc_voltage_init(&f->voltage, f->primary, f->secondary, f->dpdm, voltage_policy, f);
	if (ret) return ret;
	f->voltage_initialized = true;
	ret = devm_add_action_or_reset(f->dev, algorithm_stop, f); if (ret) return ret;
	platform_set_drvdata(pdev, f);
	f->alg = chg_alg_device_register(name, f->dev, f, &algorithm_ops, &props);
	if (IS_ERR(f->alg)) { ret = PTR_ERR(f->alg); f->alg = NULL; return ret; }
	f->alg->config = config;
	mutex_lock(&f->lock); f->ready = true; mutex_unlock(&f->lock);
	return 0;
}
void tran_fc_algorithm_remove(struct platform_device *pdev)
{
	struct tran_fc_algorithm *f = platform_get_drvdata(pdev);
	devm_remove_action(&pdev->dev, algorithm_stop, f); algorithm_stop(f);
}
void tran_fc_algorithm_shutdown(struct platform_device *pdev)
{
	struct tran_fc_algorithm *f = platform_get_drvdata(pdev);
	atomic_set(&f->canceled, 1); tran_fc_voltage_cancel(&f->voltage);
	mutex_lock(&f->lock); f->stopping = true; stop_locked(f, false); mutex_unlock(&f->lock);
	cancel_delayed_work_sync(&f->monitor);
}
static int algorithm_suspend(struct device *dev)
{
	struct tran_fc_algorithm *f = dev_get_drvdata(dev);
	int ret;
	atomic_set(&f->canceled, 1); tran_fc_voltage_cancel(&f->voltage);
	mutex_lock(&f->lock); f->suspended = true; ret = stop_locked(f, false); mutex_unlock(&f->lock);
	cancel_delayed_work_sync(&f->monitor); return ret;
}
static int algorithm_resume(struct device *dev)
{
	struct tran_fc_algorithm *f = dev_get_drvdata(dev);
	mutex_lock(&f->lock); f->suspended = false; mutex_unlock(&f->lock); return 0;
}
const struct dev_pm_ops tran_fc_algorithm_pm = {
	SET_SYSTEM_SLEEP_PM_OPS(algorithm_suspend, algorithm_resume)
};
