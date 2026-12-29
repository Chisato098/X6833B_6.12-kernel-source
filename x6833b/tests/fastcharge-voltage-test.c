// SPDX-License-Identifier: GPL-2.0-only
/* Real voltage component + real charger class, with RAM-only charger ops. */
#include <linux/completion.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/of.h>

/* No platform driver, physical bus, replacement exports or policy registration. */
#undef EXPORT_SYMBOL_GPL
#define EXPORT_SYMBOL_GPL(symbol)
#include "tran_fastcharge_voltage.c"

enum event {
	VBUS, CHIP, DISABLE_PRIMARY, DISABLE_SECONDARY,
	DP06, DP3_ON, DM06, RECOVER_PRIMARY, RECOVER_DPDM, DP3_OFF, TC30_ON, TC30_OFF,
};

static struct {
	struct tran_fc_voltage fc;
	struct charger_device *primary, *secondary, *dpdm;
	unsigned int calls, checks, fail_at, fail_at2, cancel_at, deny_at;
	int fault, fault2, deny_error;
	unsigned int trace[64], vbus, override;
	bool dp06, dm06, dp3, tc30, primary_enabled, secondary_enabled;
	bool split, dual, stuck, override_high, block, signal;
	struct completion inside, release, done, unreg_started, unreg_done;
	int result;
	enum tran_fc_protocol protocol;
} ram;
static unsigned int cases, failures;
module_param(cases, uint, 0444);
module_param(failures, uint, 0444);

#define CHECK(expr) do { \
	cases++; \
	if (!(expr)) { \
		failures++; \
		pr_err("FASTCHARGE-VOLTAGE FAIL line=%d expr=%s\n", __LINE__, #expr); \
	} \
} while (0)

static int event(unsigned int which)
{
	if (ram.calls < ARRAY_SIZE(ram.trace))
		ram.trace[ram.calls] = which;
	ram.calls++;
	if (!ram.stuck)
		ram.vbus = ram.tc30 ? 7500000 :
			(ram.dp06 && ram.dm06 && ram.dp3 ? 9000000 : 5000000);
	if (ram.cancel_at == ram.calls)
		tran_fc_voltage_cancel(&ram.fc);
	if (ram.fail_at == ram.calls)
		return ram.fault;
	if (ram.fail_at2 == ram.calls)
		return ram.fault2;
	return 0;
}

static int get_vbus(struct charger_device *dev, u32 *uv)
{
	int ret = event(VBUS);

	CHECK(dev == ram.primary);
	if (!ret)
		*uv = ram.override_high && (ram.tc30 || (ram.dp06 && ram.dm06 && ram.dp3)) ?
			ram.override : ram.vbus;
	return ret;
}

static int is_chip_enabled(struct charger_device *dev, bool *enabled)
{
	int ret = event(CHIP);

	CHECK(dev == ram.secondary);
	if (!ret)
		*enabled = true;
	return ret;
}

static int enable(struct charger_device *dev, bool enabled)
{
	CHECK(!enabled); /* This component must never re-enable charging. */
	if (dev == ram.primary) {
		ram.primary_enabled = enabled;
		return event(DISABLE_PRIMARY);
	}
	CHECK(dev == ram.secondary);
	ram.secondary_enabled = enabled;
	return event(DISABLE_SECONDARY);
}

static int dp06(struct charger_device *dev)
{
	CHECK(dev == (ram.split ? ram.dpdm : ram.primary));
	ram.dp06 = true;
	if (ram.block) {
		complete(&ram.inside);
		wait_for_completion(&ram.release);
	}
	return event(DP06);
}

static int dp3(struct charger_device *dev, bool enabled)
{
	CHECK(dev == ram.primary);
	ram.dp3 = enabled;
	return event(enabled ? DP3_ON : DP3_OFF);
}

static int dm06(struct charger_device *dev)
{
	int ret;

	CHECK(dev == (ram.split ? ram.dpdm : ram.primary));
	ram.dm06 = true;
	ret = event(DM06);
	if (ram.signal)
		complete(&ram.inside);
	return ret;
}

static int recover(struct charger_device *dev)
{
	CHECK(dev == (ram.split ? ram.dpdm : ram.primary));
	ram.dp06 = ram.dm06 = false;
	if (dev == ram.primary)
		ram.dp3 = false;
	return event(dev == ram.primary ? RECOVER_PRIMARY : RECOVER_DPDM);
}

static int tc30(struct charger_device *dev, bool enabled)
{
	int ret;

	CHECK(dev == ram.primary);
	ram.tc30 = enabled;
	ret = event(enabled ? TC30_ON : TC30_OFF);
	if (enabled && ram.signal)
		complete(&ram.inside);
	return ret;
}

static const struct charger_ops ops = {
	.get_vbus_adc = get_vbus, .is_chip_enabled = is_chip_enabled, .enable = enable,
};
static const struct tran_charger_ops extra = {
	.set_dp_0_6_v = dp06, .set_dp_3_0_v = dp3, .set_dm_0_6_v = dm06,
	.set_dm_dp_dm_recover = recover, .set_tc30_gpio_enable = tc30,
};
static const struct tran_charger_ops unsupported = { };

static int policy_check(void *data, unsigned int target_uv)
{
	CHECK(data == &ram);
	CHECK(target_uv == (ram.protocol == TRAN_FC_HVDCP20 ? 9000000 : 7500000));
	ram.checks++;
	return ram.deny_at == ram.checks ? ram.deny_error : 0;
}

static void fresh(unsigned int topology, enum tran_fc_protocol protocol)
{
	ram.calls = ram.checks = ram.fail_at = ram.fail_at2 = ram.cancel_at = ram.deny_at = 0;
	ram.fault = -EREMOTEIO;
	ram.fault2 = -EIO;
	ram.deny_error = -EPERM;
	ram.vbus = 5000000;
	ram.dp06 = ram.dm06 = ram.dp3 = ram.tc30 = false;
	ram.stuck = ram.override_high = ram.block = ram.signal = false;
	ram.primary_enabled = ram.secondary_enabled = true;
	ram.split = topology & 2;
	ram.dual = topology & 1;
	ram.protocol = protocol;
	memset(ram.trace, 0xff, sizeof(ram.trace));
	CHECK(!tran_fc_voltage_init(&ram.fc, ram.primary, ram.dual ? ram.secondary : NULL,
				   ram.split ? ram.dpdm : NULL, policy_check, &ram));
}

static void finish(void)
{
	/* Faults removed before explicit reset/exit, never before checking errors. */
	ram.fail_at = ram.fail_at2 = ram.cancel_at = 0;
	ram.stuck = ram.override_high = false;
	CHECK(!tran_fc_voltage_exit(&ram.fc));
}

static void check_sequence(unsigned int start, const unsigned int *sequence, size_t count)
{
	unsigned int i;

	CHECK(ram.calls == start + count);
	for (i = 0; i < count; i++)
		CHECK(ram.trace[start + i] == sequence[i]);
}

static void basic_tests(void)
{
	unsigned int topology, before, forward, i, j, max_checks;
	int protocol, error, refs[3];
	int errors[] = { -EREMOTEIO, 1 };
	int policy_errors[] = { -ENODEV, -EAGAIN, -EOPNOTSUPP, -ERANGE, 1 };
	const unsigned int hv_start[] = { DP06, DP3_ON, DM06, VBUS };
	const unsigned int tc_start[] = { TC30_ON, VBUS };
	const unsigned int hv_end[] = { RECOVER_PRIMARY, VBUS };
	const unsigned int hv_split_end[] = { RECOVER_DPDM, DP3_OFF, VBUS };
	const unsigned int tc_end[] = { TC30_OFF, VBUS };
	unsigned int values[] = { 0, 1, 6500000, 8000000, 8499999, 8500000,
		8999999, 9000000, 9499999, 9999999, 10000000, 11000000, U32_MAX };

	CHECK(tran_fc_voltage_init(NULL, ram.primary, NULL, NULL, policy_check, &ram) == -EINVAL);
	CHECK(tran_fc_voltage_init(&ram.fc, NULL, NULL, NULL, policy_check, &ram) == -EINVAL);
	CHECK(tran_fc_voltage_init(&ram.fc, ERR_PTR(-ENODEV), NULL, NULL, policy_check, &ram) == -EINVAL);
	CHECK(tran_fc_voltage_init(&ram.fc, ram.primary, ERR_PTR(-ENODEV), NULL, policy_check, &ram) == -EINVAL);
	CHECK(tran_fc_voltage_init(&ram.fc, ram.primary, NULL, ERR_PTR(-ENODEV), policy_check, &ram) == -EINVAL);
	CHECK(tran_fc_voltage_init(&ram.fc, ram.primary, NULL, NULL, NULL, &ram) == -EINVAL);
	CHECK(tran_fc_voltage_init(&ram.fc, ram.primary, ram.primary, NULL, policy_check, &ram) == -EINVAL);
	CHECK(tran_fc_voltage_init(&ram.fc, ram.primary, ram.secondary, ram.secondary, policy_check, &ram) == -EINVAL);
	CHECK(tran_fc_voltage_request(NULL, TRAN_FC_TC30) == -EINVAL);
	CHECK(tran_fc_voltage_reset(NULL) == -EINVAL);
	CHECK(tran_fc_voltage_exit(NULL) == -EINVAL);
	for (topology = 0; topology < 4; topology++) {
		for (protocol = TRAN_FC_HVDCP20; protocol <= TRAN_FC_TC30; protocol++) {
			refs[0] = kref_read(&ram.primary->dev.kobj.kref);
			refs[1] = kref_read(&ram.secondary->dev.kobj.kref);
			refs[2] = kref_read(&ram.dpdm->dev.kobj.kref);
			fresh(topology, protocol);
			for (i = 2; i < 8; i++)
				CHECK(tran_fc_voltage_request(&ram.fc, i) == -EINVAL);
			CHECK(!ram.calls && !ram.checks);
			CHECK(!tran_fc_voltage_request(&ram.fc, protocol));
			CHECK(ram.fc.engaged && !ram.fc.cleanup_error && !ram.fc.disable_error);
			CHECK(ram.primary_enabled && (!ram.dual || !ram.secondary_enabled));
			CHECK(ram.vbus == (protocol == TRAN_FC_HVDCP20 ? 9000000 : 7500000));
			forward = ram.calls;
			max_checks = ram.checks;
			CHECK(ram.trace[0] == VBUS);
			if (ram.dual)
				CHECK(ram.trace[1] == CHIP && ram.trace[2] == DISABLE_SECONDARY);
			check_sequence(ram.dual ? 3 : 1,
				       protocol == TRAN_FC_HVDCP20 ? hv_start : tc_start,
				       protocol == TRAN_FC_HVDCP20 ? ARRAY_SIZE(hv_start) : ARRAY_SIZE(tc_start));
			CHECK(tran_fc_voltage_request(&ram.fc, protocol) == -EBUSY);
			CHECK(ram.calls == forward);
			CHECK(!tran_fc_voltage_reset(&ram.fc));
			if (protocol == TRAN_FC_TC30)
				check_sequence(forward, tc_end, ARRAY_SIZE(tc_end));
			else if (ram.split)
				check_sequence(forward, hv_split_end, ARRAY_SIZE(hv_split_end));
			else
				check_sequence(forward, hv_end, ARRAY_SIZE(hv_end));
			CHECK(!ram.fc.engaged && ram.vbus == 5000000);
			before = ram.calls;
			CHECK(!tran_fc_voltage_reset(&ram.fc) && ram.calls == before);
			finish();
			CHECK(kref_read(&ram.primary->dev.kobj.kref) == refs[0]);
			CHECK(kref_read(&ram.secondary->dev.kobj.kref) == refs[1]);
			CHECK(kref_read(&ram.dpdm->dev.kobj.kref) == refs[2]);
			before = ram.calls;
			CHECK(tran_fc_voltage_request(&ram.fc, protocol) == -ECANCELED);
			CHECK(ram.calls == before);
			for (i = 0; i < ARRAY_SIZE(policy_errors); i++) {
				fresh(topology, protocol);
				ram.deny_at = 1;
				ram.deny_error = policy_errors[i];
				CHECK(tran_fc_voltage_request(&ram.fc, protocol) ==
				      (policy_errors[i] > 0 ? -EIO : policy_errors[i]));
				CHECK(!ram.calls && !ram.fc.engaged);
				finish();
			}

			/* Every actual forward supplier call can fail, including positive status. */
			for (j = 0; j < ARRAY_SIZE(errors); j++) {
				for (i = 1; i <= forward; i++) {
					fresh(topology, protocol);
					ram.fail_at = i;
					ram.fault = errors[j];
					error = tran_fc_voltage_request(&ram.fc, protocol);
					CHECK(error == (errors[j] > 0 ? -EIO : errors[j]));
					CHECK(!ram.fc.engaged && !ram.fc.cleanup_error);
					CHECK(ram.vbus == 5000000 && ram.primary_enabled);
					finish();
				}
			}
			/* Policy denial at every checkpoint, including after the final ADC. */
			for (i = 1; i <= max_checks; i++) {
				fresh(topology, protocol);
				ram.deny_at = i;
				CHECK(tran_fc_voltage_request(&ram.fc, protocol) == -EPERM);
				CHECK(!ram.fc.engaged && ram.vbus == 5000000);
				CHECK(i != 1 || ram.calls == 0);
				finish();
			}
			/* Cancellation from inside every supplier callback must not be lost. */
			for (i = 1; i <= forward; i++) {
				fresh(topology, protocol);
				ram.cancel_at = i;
				CHECK(tran_fc_voltage_request(&ram.fc, protocol) == -ECANCELED);
				CHECK(!ram.fc.engaged && ram.vbus == 5000000);
				finish();
			}
		}
	}
	/* Strict 1V boundary and full u32 ADC values, not signed abs()/wraparound. */
	for (protocol = TRAN_FC_HVDCP20; protocol <= TRAN_FC_TC30; protocol++) {
		for (i = 0; i < ARRAY_SIZE(values); i++) {
			u32 target = protocol == TRAN_FC_HVDCP20 ? 9000000 : 7500000;
			u32 delta = values[i] > target ? values[i] - target : target - values[i];

			fresh(3, protocol);
			ram.override_high = true;
			ram.override = values[i];
			CHECK(tran_fc_voltage_request(&ram.fc, protocol) ==
			      (delta < 1000000 ? 0 : -ERANGE));
			CHECK(ram.fc.engaged == (delta < 1000000));
			finish();
			fresh(3, protocol);
			ram.stuck = true;
			ram.vbus = values[i];
			delta = values[i] > 5000000 ? values[i] - 5000000 : 5000000 - values[i];
			if (delta >= 1000000) {
				CHECK(tran_fc_voltage_request(&ram.fc, protocol) == -ERANGE);
				CHECK(ram.calls == 1 && !ram.fc.engaged);
			}
			finish();
		}
	}
}

static void cleanup_tests(void)
{
	unsigned int topology, i, first, cleanup_count;
	int protocol;

	for (topology = 0; topology < 4; topology++) {
		for (protocol = TRAN_FC_HVDCP20; protocol <= TRAN_FC_TC30; protocol++) {
			cleanup_count = protocol == TRAN_FC_HVDCP20 && (topology & 2) ? 3 : 2;
			for (i = 1; i <= cleanup_count; i++) {
				fresh(topology, protocol);
				CHECK(!tran_fc_voltage_request(&ram.fc, protocol));
				first = ram.calls;
				ram.fail_at = first + i;
				CHECK(tran_fc_voltage_reset(&ram.fc) == -EREMOTEIO);
				CHECK(ram.fc.engaged && ram.fc.cleanup_error == -EREMOTEIO);
				CHECK(!ram.fc.disable_error && !ram.primary_enabled);
				CHECK(!ram.dual || !ram.secondary_enabled);
				CHECK(ram.calls == first + cleanup_count + 1 + (ram.dual ? 1 : 0));
				CHECK(tran_fc_voltage_request(&ram.fc, protocol) == -EBUSY);
				finish();
				CHECK(!ram.primary_enabled); /* Recovery never raises a safety limit. */
			}
		}
	}
	/* Stuck high VBUS: preserve original error AND expose independent cleanup failures. */
	fresh(3, TRAN_FC_HVDCP20);
	CHECK(!tran_fc_voltage_request(&ram.fc, ram.protocol));
	ram.stuck = true;
	ram.fail_at = ram.calls + 1;
	ram.fail_at2 = ram.calls + 4; /* Emergency primary disable fails too. */
	CHECK(tran_fc_voltage_reset(&ram.fc) == -EREMOTEIO);
	CHECK(ram.fc.cleanup_error == -EREMOTEIO && ram.fc.disable_error == -EIO);
	CHECK(ram.fc.engaged && !ram.secondary_enabled);
	finish();
}

static void park_until_stopped(void)
{
	for (;;) {
		set_current_state(TASK_INTERRUPTIBLE);
		if (kthread_should_stop())
			break;
		schedule();
	}
	__set_current_state(TASK_RUNNING);
}

static int request_thread(void *arg)
{
	ram.result = tran_fc_voltage_request(&ram.fc, ram.protocol);
	complete(&ram.done);
	park_until_stopped();
	return 0;
}

static int unregister_thread(void *arg)
{
	complete(&ram.unreg_started);
	charger_device_unregister(arg);
	complete(&ram.unreg_done);
	park_until_stopped();
	return 0;
}

static void concurrency_tests(void)
{
	struct task_struct *request, *remove;
	struct charger_device *saved;
	unsigned int protocol, teardown;
	int ret;

	for (protocol = TRAN_FC_HVDCP20; protocol <= TRAN_FC_TC30; protocol++) {
		for (teardown = 0; teardown < 2; teardown++) {
			fresh(3, protocol);
			ram.signal = true;
			init_completion(&ram.inside);
			init_completion(&ram.done);
			request = kthread_run(request_thread, NULL, "fc-ram-request");
			if (IS_ERR(request)) {
				CHECK(false);
				finish();
				continue;
			}
			CHECK(wait_for_completion_timeout(&ram.inside, msecs_to_jiffies(3000)));
			if (teardown)
				CHECK(!tran_fc_voltage_exit(&ram.fc));
			else
				tran_fc_voltage_cancel(&ram.fc);
			CHECK(wait_for_completion_timeout(&ram.done, msecs_to_jiffies(3000)));
			kthread_stop(request);
			CHECK(ram.result == -ECANCELED && !ram.fc.engaged);
			CHECK(ram.vbus == 5000000);
			if (!teardown)
				finish();
		}
	}
	/* Real SRCU provider unregister must drain an in-flight charger callback. */
	saved = ram.dpdm;
	ram.dpdm = tran_charger_device_register("fc-ram-removable", NULL, &ram, &ops, NULL, &extra);
	if (IS_ERR(ram.dpdm)) {
		CHECK(false);
		ram.dpdm = saved;
		return;
	}
	fresh(3, TRAN_FC_HVDCP20);
	ram.block = true;
	init_completion(&ram.inside);
	init_completion(&ram.release);
	init_completion(&ram.done);
	init_completion(&ram.unreg_started);
	init_completion(&ram.unreg_done);
	request = kthread_run(request_thread, NULL, "fc-ram-request");
	if (IS_ERR(request)) {
		CHECK(false);
		finish();
		charger_device_unregister(ram.dpdm);
		goto restore;
	}
	CHECK(wait_for_completion_timeout(&ram.inside, msecs_to_jiffies(3000)));
	remove = kthread_run(unregister_thread, ram.dpdm, "fc-ram-unregister");
	if (IS_ERR(remove)) {
		CHECK(false);
		complete(&ram.release);
		wait_for_completion(&ram.done);
		kthread_stop(request);
		finish();
		charger_device_unregister(ram.dpdm);
		goto restore;
	}
	CHECK(wait_for_completion_timeout(&ram.unreg_started, msecs_to_jiffies(3000)));
	CHECK(!wait_for_completion_timeout(&ram.unreg_done, msecs_to_jiffies(20)));
	complete(&ram.release);
	CHECK(wait_for_completion_timeout(&ram.unreg_done, msecs_to_jiffies(3000)));
	CHECK(wait_for_completion_timeout(&ram.done, msecs_to_jiffies(3000)));
	kthread_stop(request);
	kthread_stop(remove);
	CHECK(ram.result == -ENOTSUPP || ram.result == -EOPNOTSUPP);
	CHECK(ram.fc.engaged && ram.fc.cleanup_error && !ram.primary_enabled);
	ret = tran_fc_voltage_exit(&ram.fc);
	CHECK(ret == -ENOTSUPP || ret == -EOPNOTSUPP);
restore:
	ram.dpdm = saved;
}

static int __init fastcharge_voltage_test_init(void)
{
	struct device_node *marker;
	const char *model;
	struct charger_device *saved;
	int ret;

	marker = of_find_node_by_path("/fastcharge-voltage-fixture");
	if (!marker)
		return -ENODEV;
	of_node_put(marker);
	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt"))
		return -ENODEV;
	ram.primary = tran_charger_device_register("fc-ram-primary", NULL, &ram, &ops, NULL, &extra);
	if (IS_ERR(ram.primary))
		return PTR_ERR(ram.primary);
	ram.secondary = tran_charger_device_register("fc-ram-secondary", NULL, &ram, &ops, NULL, &extra);
	if (IS_ERR(ram.secondary)) {
		ret = PTR_ERR(ram.secondary);
		goto primary;
	}
	ram.dpdm = tran_charger_device_register("fc-ram-dpdm", NULL, &ram, &ops, NULL, &extra);
	if (IS_ERR(ram.dpdm)) {
		ret = PTR_ERR(ram.dpdm);
		goto secondary;
	}
	basic_tests();
	cleanup_tests();
	concurrency_tests();
	/* Missing optional operation is not a successful negotiation. */
	saved = ram.dpdm;
	ram.dpdm = tran_charger_device_register("fc-ram-unsupported", NULL, &ram, &ops, NULL, &unsupported);
	if (IS_ERR(ram.dpdm)) {
		CHECK(false);
	} else {
		fresh(2, TRAN_FC_HVDCP20);
		CHECK(tran_fc_voltage_request(&ram.fc, ram.protocol) == -ENOTSUPP);
		CHECK(ram.fc.engaged && ram.fc.cleanup_error == -ENOTSUPP && !ram.primary_enabled);
		CHECK(tran_fc_voltage_exit(&ram.fc) == -ENOTSUPP);
		charger_device_unregister(ram.dpdm);
	}
	ram.dpdm = saved;
	pr_info("FASTCHARGE-VOLTAGE cases=%u failures=%u\n", cases, failures);
	ret = failures ? -EINVAL : 0;
	charger_device_unregister(ram.dpdm);
secondary:
	charger_device_unregister(ram.secondary);
primary:
	charger_device_unregister(ram.primary);
	return ret;
}

static void __exit fastcharge_voltage_test_exit(void) { }
module_init(fastcharge_voltage_test_init);
module_exit(fastcharge_voltage_test_exit);
