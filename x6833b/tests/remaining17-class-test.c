// SPDX-License-Identifier: GPL-2.0-only
/* Actual adapter/algorithm public APIs and callback withdrawal, RAM suppliers. */
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/slab.h>
#include "adapter_class.h"
#include "mtk_charger_algorithm_class.h"
#include "tran_otg.h"
#include "tran_usb_owner.h"

struct class_fixture {
	struct completion entered, release, caller_done, unregister_started, unregister_done;
	struct adapter_device *adapter;
	struct chg_alg_device *algorithm;
	struct task_struct *caller, *remover;
	bool test_algorithm, blocking, registered;
	int result, calls, guard_calls;
};
static struct class_fixture fixture;
static unsigned int cases;
module_param(cases, uint, 0444);
static int check(bool condition, const char *text)
{
	cases++;
	if (condition) return 0;
	pr_err("REMAINING17-CLASS FAIL %s case=%u\n", text, cases); return -EINVAL;
}
#define CHECK(condition, text) do { ret = check(condition, text); if (ret) goto out; } while (0)
static int callback(struct class_fixture *f)
{
	f->calls++;
	if (f->blocking) {
		complete(&f->entered);
		if (!wait_for_completion_timeout(&f->release, msecs_to_jiffies(5000))) return -ETIMEDOUT;
	}
	return 0;
}
static int adapter_reset(struct adapter_device *dev) { return callback(adapter_dev_get_drvdata(dev)); }
static int algorithm_init(struct chg_alg_device *dev) { return callback(chg_alg_dev_get_drvdata(dev)); }
static const struct adapter_ops adapter_ops = { .send_hardreset = adapter_reset };
static const struct chg_alg_ops algorithm_ops = { .init_algo = algorithm_init };
static int caller_thread(void *data)
{
	struct class_fixture *f = data;
	f->result = f->test_algorithm ? chg_alg_init_algo(f->algorithm) : adapter_dev_send_hardreset(f->adapter);
	complete(&f->caller_done);
	while (!kthread_should_stop()) schedule_timeout_interruptible(HZ);
	return 0;
}
static int remover_thread(void *data)
{
	struct class_fixture *f = data;
	complete(&f->unregister_started);
	if (f->test_algorithm) chg_alg_device_unregister(f->algorithm);
	else adapter_device_unregister(f->adapter);
	f->registered = false;
	complete(&f->unregister_done);
	while (!kthread_should_stop()) schedule_timeout_interruptible(HZ);
	return 0;
}
static int exercise_class(bool algorithm, struct device *parent)
{
	struct class_fixture *f = &fixture;
	struct device *dev = NULL;
	int i, ret;
	memset(f, 0, sizeof(*f)); f->test_algorithm = algorithm;
	init_completion(&f->entered); init_completion(&f->release);
	init_completion(&f->caller_done); init_completion(&f->unregister_started);
	init_completion(&f->unregister_done);
	if (algorithm) {
		CHECK(PTR_ERR(chg_alg_device_register("bad/name", parent, f, &algorithm_ops, NULL)) == -EINVAL, "invalid algorithm name refused");
		f->algorithm = chg_alg_device_register("remaining17-algorithm", parent, f, &algorithm_ops, NULL);
		CHECK(!IS_ERR(f->algorithm), "real algorithm registration");
		dev = &f->algorithm->dev; f->registered = true; get_device(dev);
		CHECK(chg_alg_dev_get_drvdata(f->algorithm) == f && dev_get_drvdata(dev) == f, "algorithm data published before callbacks");
		CHECK(chg_alg_get_prop(f->algorithm, ALG_MAX_VBUS, NULL) == -EINVAL, "algorithm NULL output refused");
		CHECK(chg_alg_start_algo(f->algorithm) == -EOPNOTSUPP, "unsupported operation is not success");
		CHECK(!chg_alg_init_algo(f->algorithm) && f->calls == 1, "actual algorithm callback");
	} else {
		CHECK(PTR_ERR(adapter_device_register("bad/name", parent, f, &adapter_ops, NULL)) == -EINVAL, "invalid adapter name refused");
		f->adapter = adapter_device_register("remaining17-adapter", parent, f, &adapter_ops, NULL);
		CHECK(!IS_ERR(f->adapter), "real adapter registration");
		dev = &f->adapter->dev; f->registered = true; get_device(dev);
		CHECK(adapter_dev_get_drvdata(f->adapter) == f && dev_get_drvdata(dev) == f, "adapter data published before callbacks");
		CHECK(adapter_dev_get_output(f->adapter, NULL, NULL) == -EINVAL, "adapter NULL output refused");
		CHECK(adapter_dev_enable_wdt(f->adapter, true) == -EOPNOTSUPP, "unsupported adapter op is not success");
		CHECK(!adapter_dev_send_hardreset(f->adapter) && f->calls == 1, "actual adapter callback");
	}
	f->blocking = true;
	f->caller = kthread_run(caller_thread, f, "remaining17-call");
	CHECK(!IS_ERR(f->caller), "start real callback thread");
	CHECK(wait_for_completion_timeout(&f->entered, msecs_to_jiffies(3000)), "callback has actually entered");
	f->remover = kthread_run(remover_thread, f, "remaining17-remove");
	CHECK(!IS_ERR(f->remover), "start unregister thread");
	CHECK(wait_for_completion_timeout(&f->unregister_started, msecs_to_jiffies(3000)), "unregister started");
	/* Observe actual withdrawal, not just that the remover thread was queued. */
	for (i = 0; i < 200; i++) {
		if (algorithm ? !READ_ONCE(f->algorithm->ops) : !READ_ONCE(f->adapter->ops)) break;
		msleep(5);
	}
	CHECK(i < 200, "operations actually withdrawn before drain check");
	CHECK(!wait_for_completion_timeout(&f->unregister_done, msecs_to_jiffies(30)), "unregister drains blocked actual callback");
	complete_all(&f->release);
	CHECK(wait_for_completion_timeout(&f->caller_done, msecs_to_jiffies(3000)), "callback returned");
	CHECK(!f->result, "callback result retained");
	CHECK(wait_for_completion_timeout(&f->unregister_done, msecs_to_jiffies(3000)), "unregister completed after callback drain");
	CHECK((algorithm ? chg_alg_init_algo(f->algorithm) : adapter_dev_send_hardreset(f->adapter)) == -ENODEV, "retained reference refuses callback after withdrawal");
	CHECK(f->calls == 2, "withdrawal never dispatches stale provider");
	ret = 0;
out:
	complete_all(&f->release);
	if (!IS_ERR_OR_NULL(f->caller)) kthread_stop(f->caller);
	if (!IS_ERR_OR_NULL(f->remover)) kthread_stop(f->remover);
	if (f->registered) {
		if (algorithm) chg_alg_device_unregister(f->algorithm); else adapter_device_unregister(f->adapter);
	}
	if (dev) put_device(dev);
	return ret;
}
static int guard_begin(void *data, struct device *client, enum tran_usb_path path, u32 uv, u32 ua)
{ ((struct class_fixture *)data)->guard_calls++; return -EPERM; }
static int guard_check(void *data, struct device *client, enum tran_usb_path path, u32 uv, u32 ua)
{ ((struct class_fixture *)data)->guard_calls++; return -EPERM; }
static int guard_end(void *data, struct device *client)
{ ((struct class_fixture *)data)->guard_calls++; return 0; }
static int __init class_test_init(void)
{
	struct device_node *marker;
	struct device *parent;
	struct tran_usb_guard guard;
	struct tran_usb_lease lease = { };
	const char *model;
	int i, ret;
	bool registered = false;
	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt")) return -EPERM;
	marker = of_find_node_by_path("/remaining17-fixture"); if (!marker) return -EPERM;
	of_node_put(marker);
	parent = root_device_register("remaining17-class-ram"); if (IS_ERR(parent)) return PTR_ERR(parent);
	for (i = 0; i < 3; i++) {
		ret = exercise_class(false, parent); if (ret) goto out;
		ret = exercise_class(true, parent); if (ret) goto out;
	}
	CHECK(tran_usb_register_guard(NULL) == -EINVAL, "NULL real connector guard refused");
	guard = (struct tran_usb_guard){ .dev = parent, .owner = THIS_MODULE, .data = &fixture,
		.begin = guard_begin, .check = guard_check, .end = guard_end };
	CHECK(!tran_usb_register_guard(&guard), "typed real guard registration"); registered = true;
	CHECK(tran_usb_register_guard(&guard) == -EBUSY, "single policy owner");
	for (i = TRAN_USB_RFC; i <= TRAN_USB_OTG; i++) {
		CHECK(tran_usb_claim(parent, i, 5000000, 500000, &lease) == -ENODEV, "absent physical mux not fabricated by a guard");
		CHECK(!lease.generation && !lease.client, "no lease on absent device");
	}
	CHECK(!fixture.guard_calls, "no physical owner callback on absent mux");
	CHECK(tran_otg_enable_vbus(1) == -ENODEV, "absent OTG supplier not permission to source");
	CHECK(tran_get_otg_enable() == -ENODEV, "no invented OTG state");
	CHECK(emark_line_check() == -ENODEV, "no invented e-marker data");
	pr_info("REMAINING17-CLASS cases=%u result=0\n", cases);
	ret = 0;
out:
	if (registered) tran_usb_unregister_guard(&guard);
	root_device_unregister(parent); return ret;
}
static void __exit class_test_exit(void) { }
module_init(class_test_init);
module_exit(class_test_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Guarded remaining17 real class callback lifetimes; no hardware registration");
