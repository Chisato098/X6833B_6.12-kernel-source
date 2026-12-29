// SPDX-License-Identifier: GPL-2.0-only
/*
 * X6833B HVDCP20/TC30 voltage transaction, isolated from unfinished policy.
 * Operation order/250 ms settle: owner's pinned V908 modules, functions
 * hvdcp20_set_ta_vchr, tc30_set_ta_vchr and their reset paths. See PORTING notes.
 */
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/module.h>

#include "charger_transsion.h"
#include "tran_fastcharge_voltage.h"

#define TRAN_FC_SETTLE_MS 250
#define TRAN_FC_TOLERANCE_UV 1000000U

static int tran_fc_status(int ret)
{
	/* These charger APIs specify zero success, not a byte count. */
	return ret > 0 ? -EIO : ret;
}

static void tran_fc_first_error(int *first, int ret)
{
	ret = tran_fc_status(ret);
	if (!*first && ret)
		*first = ret;
}

static int tran_fc_check(struct tran_fc_voltage *fc, s64 generation, u32 target)
{
	int ret;

	if (atomic_read(&fc->stopping) || atomic64_read(&fc->generation) != generation)
		return -ECANCELED;
	ret = tran_fc_status(fc->check(fc->policy_data, target));
	/* A policy callback may itself observe unplug and cancel this request. */
	if (!ret && (atomic_read(&fc->stopping) ||
		     atomic64_read(&fc->generation) != generation))
		ret = -ECANCELED;
	return ret;
}

static int tran_fc_measure(struct tran_fc_voltage *fc, u32 target)
{
	u32 measured = 0, delta;
	int ret = tran_fc_status(charger_dev_get_vbus(fc->primary, &measured));

	if (ret)
		return ret;
	/* Unsigned subtraction in the correct direction avoids signed overflow. */
	delta = measured > target ? measured - target : target - measured;
	return delta < TRAN_FC_TOLERANCE_UV ? 0 : -ERANGE;
}

/* Caller holds lock. Never skip recovery merely because cancel() was called. */
static int tran_fc_reset_locked(struct tran_fc_voltage *fc)
{
	int ret = 0;

	fc->disable_error = 0;
	if (!fc->engaged) {
		fc->cleanup_error = 0;
		return 0;
	}
	if (fc->protocol == TRAN_FC_HVDCP20) {
		tran_fc_first_error(&ret, charger_dev_set_dm_dp_dm_recover(fc->dpdm));
		if (fc->dpdm != fc->primary)
			tran_fc_first_error(&ret, charger_dev_set_dp_3_0_v(fc->primary, false));
	} else {
		tran_fc_first_error(&ret, charger_dev_set_tc30_gpio_enable(fc->primary, false));
	}
	msleep(TRAN_FC_SETTLE_MS);
	tran_fc_first_error(&ret, tran_fc_measure(fc, 5000000));
	fc->cleanup_error = ret;
	if (ret) {
		/* No successful reset claim, no new negotiation after uncertain VBUS. */
		tran_fc_first_error(&fc->disable_error, charger_dev_enable(fc->primary, false));
		if (fc->secondary)
			tran_fc_first_error(&fc->disable_error,
					   charger_dev_enable(fc->secondary, false));
	} else {
		fc->engaged = false;
	}
	return ret;
}

int tran_fc_voltage_init(struct tran_fc_voltage *fc,
		struct charger_device *primary, struct charger_device *secondary,
		struct charger_device *dpdm,
		int (*check)(void *policy_data, unsigned int target_uv), void *policy_data)
{
	if (!fc || IS_ERR_OR_NULL(primary) || IS_ERR(secondary) || IS_ERR(dpdm) || !check)
		return -EINVAL;
	if (secondary == primary || (secondary && secondary == dpdm))
		return -EINVAL;
	mutex_init(&fc->lock);
	init_waitqueue_head(&fc->wait);
	atomic64_set(&fc->generation, 0);
	atomic_set(&fc->stopping, 0);
	fc->primary = primary;
	fc->secondary = secondary;
	fc->dpdm = dpdm ? dpdm : primary;
	get_device(&fc->primary->dev);
	if (secondary)
		get_device(&secondary->dev);
	get_device(&fc->dpdm->dev);
	fc->check = check;
	fc->policy_data = policy_data;
	fc->engaged = false;
	fc->cleanup_error = fc->disable_error = 0;
	return 0;
}
EXPORT_SYMBOL_GPL(tran_fc_voltage_init);

int tran_fc_voltage_request(struct tran_fc_voltage *fc, enum tran_fc_protocol protocol)
{
	u32 target;
	s64 generation;
	int ret;
	bool enabled = false;

	if (!fc || (protocol != TRAN_FC_HVDCP20 && protocol != TRAN_FC_TC30))
		return -EINVAL;
	target = protocol == TRAN_FC_HVDCP20 ? 9000000 : 7500000;
	/* Snapshot before locking: cancellation also invalidates queued requests. */
	generation = atomic64_read(&fc->generation);
	mutex_lock(&fc->lock);
	ret = tran_fc_check(fc, generation, target);
	if (ret)
		goto out;
	if (fc->engaged) {
		ret = -EBUSY;
		goto out;
	}
	fc->cleanup_error = fc->disable_error = 0;
	/* Do not negotiate from an unknown/non-5V initial adapter state. */
	ret = tran_fc_measure(fc, 5000000);
	if (ret)
		goto out;
	if (fc->secondary) {
		ret = tran_fc_status(charger_dev_is_chip_enabled(fc->secondary, &enabled));
		if (ret)
			goto out;
		if (enabled) {
			ret = tran_fc_status(charger_dev_enable(fc->secondary, false));
			if (ret)
				goto out;
		}
	}
	ret = tran_fc_check(fc, generation, target);
	if (ret)
		goto out;
	fc->protocol = protocol;
	/* Even a failed bus write can have changed a hardware output. */
	fc->engaged = true;
	if (protocol == TRAN_FC_HVDCP20) {
		ret = tran_fc_status(charger_dev_set_dp_0_6_v(fc->dpdm));
		if (ret)
			goto recover;
		ret = tran_fc_check(fc, generation, target);
		if (ret)
			goto recover;
		ret = tran_fc_status(charger_dev_set_dp_3_0_v(fc->primary, true));
		if (ret)
			goto recover;
		ret = tran_fc_check(fc, generation, target);
		if (ret)
			goto recover;
		ret = tran_fc_status(charger_dev_set_dm_0_6_v(fc->dpdm));
	} else {
		ret = tran_fc_status(charger_dev_set_tc30_gpio_enable(fc->primary, true));
	}
	if (ret)
		goto recover;
	wait_event_timeout(fc->wait,
		atomic_read(&fc->stopping) || atomic64_read(&fc->generation) != generation,
		msecs_to_jiffies(TRAN_FC_SETTLE_MS));
	ret = tran_fc_check(fc, generation, target);
	if (ret)
		goto recover;
	ret = tran_fc_measure(fc, target);
	if (!ret)
		ret = tran_fc_check(fc, generation, target);
	if (!ret)
		goto out;
recover:
	tran_fc_reset_locked(fc);
out:
	mutex_unlock(&fc->lock);
	return ret;
}
EXPORT_SYMBOL_GPL(tran_fc_voltage_request);

void tran_fc_voltage_cancel(struct tran_fc_voltage *fc)
{
	atomic64_inc(&fc->generation);
	wake_up_all(&fc->wait);
}
EXPORT_SYMBOL_GPL(tran_fc_voltage_cancel);

int tran_fc_voltage_reset(struct tran_fc_voltage *fc)
{
	int ret;

	if (!fc)
		return -EINVAL;
	tran_fc_voltage_cancel(fc);
	mutex_lock(&fc->lock);
	ret = tran_fc_reset_locked(fc);
	mutex_unlock(&fc->lock);
	return ret;
}
EXPORT_SYMBOL_GPL(tran_fc_voltage_reset);

int tran_fc_voltage_exit(struct tran_fc_voltage *fc)
{
	int ret;

	if (!fc)
		return -EINVAL;
	atomic_set(&fc->stopping, 1);
	tran_fc_voltage_cancel(fc);
	mutex_lock(&fc->lock);
	ret = tran_fc_reset_locked(fc);
	put_device(&fc->dpdm->dev);
	if (fc->secondary)
		put_device(&fc->secondary->dev);
	put_device(&fc->primary->dev);
	mutex_unlock(&fc->lock);
	return ret;
}
EXPORT_SYMBOL_GPL(tran_fc_voltage_exit);

MODULE_DESCRIPTION("Transsion voltage transaction component; not a stock algorithm replacement");
MODULE_LICENSE("GPL");
