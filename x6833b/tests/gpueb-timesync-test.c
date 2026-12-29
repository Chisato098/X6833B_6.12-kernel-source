// SPDX-License-Identifier: GPL-2.0-only
/* Actual timesync and mailbox provider; only the mapping and layout use RAM. */
#include <linux/clocksource.h>
#include <linux/delay.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/soc/mediatek/mtk-mbox.h>
#include "gpueb_ipi.h"

struct mtk_mbox_device gpueb_mboxdev;
struct mtk_mbox_info *gpueb_mbox_info;
struct mtk_mbox_pin_send *gpueb_mbox_pin_send;
unsigned int g_ghpm_support;

static unsigned int cases, failures, work_allocations, actions;
static bool fail_work, fail_action;
static int timer_id = 1, timer_offset = 12, slot_bytes = 4;
static unsigned int ts_mbox = 1;
static atomic_t writes = ATOMIC_INIT(0), bad_writes = ATOMIC_INIT(0);
static atomic_t byte_copies = ATOMIC_INIT(0);
static atomic_t write_calls = ATOMIC_INIT(0);
static unsigned int write_word, fail_word;
static int write_error;
static bool fault_delivered;
static DECLARE_WAIT_QUEUE_HEAD(write_wait);
static u32 ram[32];
static struct mtk_mbox_info info[2];
static struct mtk_mbox_pin_send pins[3];
module_param(cases, uint, 0444);
module_param(failures, uint, 0444);

#define CHECK(expr) do { \
	cases++; \
	if (!(expr)) { \
		failures++; \
		pr_err("GPUEB-TIMESYNC FAIL line=%d expr=%s\n", __LINE__, #expr); \
	} \
} while (0)

static int ram_id(char *name)
{
	return strcmp(name, "IPI_ID_TIMER") ? -ENOENT : timer_id;
}

static int ram_offset(char *name)
{
	return strcmp(name, "IPI_ID_TIMER") ? -ENOENT : timer_offset;
}

static unsigned int ram_ts_mbox(void)
{
	return ts_mbox;
}

static int ram_slot_bytes(void)
{
	return slot_bytes;
}

static void ram_copy(void __iomem *dest, const void *src, int len)
{
	unsigned long address = (unsigned long)dest;
	unsigned long start = (unsigned long)ram;

	if (len != sizeof(u32) || address < start ||
	    address > start + sizeof(ram) - sizeof(u32)) {
		atomic_inc(&bad_writes);
		return;
	}
	/* Unlike the default provider copy, this does not round one byte to four.
	 * It exercises the documented byte-length callback contract.
	 */
	memcpy((void *)dest, src, len);
	atomic_inc(&byte_copies);
}

static int ram_write(struct mtk_mbox_device *mbdev, unsigned int mbox,
		     unsigned int slot, void *data, unsigned int len)
{
	static const unsigned int order[] = { 12, 13, 15, 14 };
	int ret;

	if (slot == order[0])
		write_word = 0;
	if (mbdev != &gpueb_mboxdev || mbox != 1 || write_word >= ARRAY_SIZE(order) ||
	    slot != order[write_word] ||
	    slot >= ARRAY_SIZE(ram) || !data || len != sizeof(u32)) {
		atomic_inc(&bad_writes);
		return -EINVAL;
	}
	write_word++;
	atomic_inc(&write_calls);
	if (write_word == fail_word && !fault_delivered)
		return write_error;
	/* Invoke the real matching provider on RAM, including its spinlock and
	 * byte-length copy callback. No mailbox probe, IRQ or physical I/O occurs.
	 */
	ret = mtk_mbox_write(mbdev, mbox, slot, data, len);
	if (ret)
		return ret;
	if (READ_ONCE(ram[slot]) != *(u32 *)data)
		atomic_inc(&bad_writes);
	atomic_inc(&writes);
	if (write_word == 4)
		wake_up_all(&write_wait);
	return write_word == fail_word ? write_error : MBOX_DONE;
}

static struct workqueue_struct *ram_create_workqueue(const char *name)
{
	work_allocations++;
	return fail_work ? NULL : create_workqueue(name);
}

static int ram_action(struct device *dev, void (*action)(void *), void *data)
{
	actions++;
	return fail_action ? -ENOMEM : devm_add_action(dev, action, data);
}

#undef EXPORT_SYMBOL
#define EXPORT_SYMBOL(symbol)
#pragma push_macro("create_workqueue")
#pragma push_macro("devm_add_action")
#undef create_workqueue
#undef devm_add_action
#define create_workqueue ram_create_workqueue
#define devm_add_action ram_action
#define gpueb_get_send_PIN_ID_by_name ram_id
#define gpueb_get_send_PIN_offset_by_name ram_offset
#define gpueb_get_ts_mbox ram_ts_mbox
#define get_gpueb_slot_size ram_slot_bytes
#define mtk_mbox_write ram_write
#include "gpueb_timesync.c"
#undef mtk_mbox_write
#undef get_gpueb_slot_size
#undef gpueb_get_ts_mbox
#undef gpueb_get_send_PIN_offset_by_name
#undef gpueb_get_send_PIN_ID_by_name
#undef devm_add_action
#undef create_workqueue
#pragma pop_macro("devm_add_action")
#pragma pop_macro("create_workqueue")

static void valid_layout(void)
{
	memset(info, 0, sizeof(info));
	memset(pins, 0, sizeof(pins));
	memset(&gpueb_mboxdev, 0, sizeof(gpueb_mboxdev));
	gpueb_mboxdev.count = ARRAY_SIZE(info);
	gpueb_mboxdev.send_count = ARRAY_SIZE(pins);
	gpueb_mboxdev.info_table = info;
	gpueb_mboxdev.pin_send_table = pins;
	gpueb_mboxdev.memcpy_to_tiny = ram_copy;
	gpueb_mbox_info = info;
	gpueb_mbox_pin_send = pins;
	timer_id = 1;
	timer_offset = 12;
	slot_bytes = 4;
	ts_mbox = 1;
	pins[0].chan_id = 2;
	pins[1].chan_id = 0;
	pins[2].chan_id = 1;
	pins[2].mbox = 1;
	pins[2].offset = 12;
	pins[2].msg_size = 4;
	info[1].slot = ARRAY_SIZE(ram);
	info[1].base = (void __iomem *)ram;
	info[1].enable = true;
	spin_lock_init(&info[1].mbox_lock);
}

static void rejected(struct platform_device *pdev, int error)
{
	unsigned int before = work_allocations;
	unsigned int before_actions = actions;
	int before_writes = atomic_read(&writes);
	int ret = gpueb_timesync_init(pdev);

	CHECK(ret == error);
	if (!ret) {
		devm_remove_action(&pdev->dev, gpueb_timesync_release, &pdev->dev);
		gpueb_timesync_release(&pdev->dev);
	}
	CHECK(work_allocations == before && actions == before_actions);
	CHECK(atomic_read(&writes) == before_writes);
	CHECK(!timesync_owner && !timesync_ctx.enabled && !timesync_workqueue);
	valid_layout();
}

static void init_write_faults(struct platform_device *pdev)
{
	unsigned int position, delivered, positive;
	int before_calls, before_writes, error;

	for (position = 1; position <= 4; position++) {
		for (delivered = 0; delivered <= 1; delivered++) {
			for (positive = 0; positive <= 1; positive++) {
				fail_word = position;
				fault_delivered = delivered;
				write_error = positive ? MBOX_PIN_BUSY : -ETIMEDOUT;
				error = positive ? -EIO : -ETIMEDOUT;
				before_calls = atomic_read(&write_calls);
				before_writes = atomic_read(&writes);
				CHECK(gpueb_timesync_init(pdev) == error);
				CHECK(atomic_read(&write_calls) == before_calls + position);
				CHECK(atomic_read(&writes) ==
				      before_writes + position - !delivered);
				CHECK(!timesync_owner && !timesync_ctx.enabled &&
				      !timesync_workqueue && !need_sync);
				CHECK(!hrtimer_active(&timesync_refresh_timer));
				CHECK(!gpueb_timesync_suspend() && !gpueb_timesync_resume());
			}
		}
	}
	fail_word = 0;
	valid_layout();
	atomic_set(&writes, 0);
	atomic_set(&byte_copies, 0);
	atomic_set(&write_calls, 0);
}

static void direct_and_pm_write_faults(void)
{
	int before;

	fail_word = 3;
	write_error = -ETIMEDOUT;
	fault_delivered = false;
	before = atomic_read(&write_calls);
	CHECK(timesync_sync_base(TIMESYNC_FLAG_SYNC) == -ETIMEDOUT);
	CHECK(need_sync && atomic_read(&write_calls) == before + 3);
	fail_word = 0;
	gpueb_timesync_update();
	CHECK(!need_sync && atomic_read(&write_calls) == before + 7);

	fail_word = 2;
	before = atomic_read(&write_calls);
	CHECK(gpueb_timesync_suspend() == -ETIMEDOUT);
	CHECK(!timesync_suspended && hrtimer_active(&timesync_refresh_timer));
	CHECK(need_sync && !latest_freeze);
	/* Stop at the error in freeze and again in its best-effort undo. */
	CHECK(atomic_read(&write_calls) == before + 4);
	fail_word = 0;
	gpueb_timesync_update();
	CHECK(!need_sync && !(ram[12] & TIMESYNC_HEADER_FREEZE) &&
	      !(ram[14] & TIMESYNC_HEADER_FREEZE));

	CHECK(!gpueb_timesync_suspend());
	fail_word = 4;
	write_error = MBOX_PIN_BUSY;
	fault_delivered = true;
	before = atomic_read(&write_calls);
	CHECK(gpueb_timesync_resume() == -EIO);
	CHECK(!timesync_suspended && hrtimer_active(&timesync_refresh_timer));
	CHECK(need_sync && !latest_freeze);
	CHECK(atomic_read(&write_calls) == before + 4);
	fail_word = 0;
	gpueb_timesync_update();
	CHECK(!need_sync && atomic_read(&write_calls) == before + 8);
}

static void deferred_write_faults(void)
{
	unsigned int position, delivered, positive;
	unsigned long flags;
	int before, error, ret;

	for (position = 1; position <= 4; position++) {
		for (delivered = 0; delivered <= 1; delivered++) {
			for (positive = 0; positive <= 1; positive++) {
				fail_word = position;
				fault_delivered = delivered;
				write_error = positive ? MBOX_PIN_BUSY : -ETIMEDOUT;
				error = positive ? -EIO : -ETIMEDOUT;
				CHECK(!timesync_sync_base(TIMESYNC_FLAG_SYNC));
				before = atomic_read(&write_calls);
				gpueb_timesync_update();
				CHECK(need_sync);
				CHECK(atomic_read(&write_calls) == before + position);
				/* The exported void ABI stays unchanged; the pending
				 * snapshot, not a false success, carries the retry.
				 */
				spin_lock_irqsave(&timesync_ctx.lock, flags);
				ret = gpueb_ts_update(0, latest_tick, latest_ts);
				spin_unlock_irqrestore(&timesync_ctx.lock, flags);
				CHECK(ret == error);
				fail_word = 0;
				before = atomic_read(&write_calls);
				gpueb_timesync_update();
				CHECK(!need_sync && atomic_read(&write_calls) == before + 4);
				CHECK(ram[13] == (u32)latest_tick && ram[15] == (u32)latest_ts);
				CHECK((ram[12] & timesync_header_ver_mask) ==
				      (ram[14] & timesync_header_ver_mask));
			}
		}
	}
}

static int ram_probe(struct platform_device *pdev)
{
	return gpueb_timesync_init(pdev);
}

static struct platform_driver ram_driver = {
	.probe = ram_probe,
	.driver.name = "gpueb-timesync-ram-only",
};

static struct platform_device *attach(void)
{
	struct platform_device *pdev;

	pdev = platform_device_register_simple("gpueb-timesync-ram-only", -1, NULL, 0);
	CHECK(!IS_ERR(pdev));
	if (!IS_ERR(pdev)) {
		CHECK(pdev->dev.driver && timesync_owner == &pdev->dev);
		if (!pdev->dev.driver) {
			platform_device_unregister(pdev);
			return ERR_PTR(-ENODEV);
		}
		CHECK(timesync_ctx.enabled && timesync_workqueue);
	}
	return pdev;
}

static void detached(struct platform_device *pdev)
{
	int before;

	platform_device_unregister(pdev);
	CHECK(!timesync_owner && !timesync_ctx.enabled && !timesync_workqueue);
	CHECK(!need_sync && !hrtimer_active(&timesync_refresh_timer));
	before = atomic_read(&writes);
	gpueb_timesync_update();
	gpueb_timesync_suspend();
	gpueb_timesync_resume();
	msleep(20);
	CHECK(atomic_read(&writes) == before);
}

static int atomic_updater(void *data)
{
	while (!kthread_should_stop()) {
		gpueb_timesync_update();
		cond_resched();
	}
	return 0;
}

static int __init gpueb_timesync_test_init(void)
{
	struct platform_device *unbound, *pdev;
	struct device_node *marker;
	struct task_struct *updater;
	unsigned long flags;
	const char *model;
	int before, ret;

	marker = of_find_node_by_path("/gpueb-timesync-fixture");
	if (!marker)
		return -ENODEV;
	of_node_put(marker);
	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt"))
		return -ENODEV;
	/* The export is safe even before initialization of the timer/work. */
	gpueb_timesync_update();
	gpueb_timesync_suspend();
	gpueb_timesync_resume();
	CHECK(!atomic_read(&writes));
	CHECK(gpueb_timesync_init(NULL) == -EINVAL);
	unbound = platform_device_alloc("gpueb-timesync-unbound", -1);
	if (!unbound)
		return -ENOMEM;
	valid_layout();
	timer_id = -ENOENT; rejected(unbound, -ENOENT);
	timer_offset = -ENODEV; rejected(unbound, -ENODEV);
	timer_id = 17; rejected(unbound, -ENOENT);
	slot_bytes = 8; rejected(unbound, -EINVAL);
	gpueb_mbox_info = NULL; rejected(unbound, -EINVAL);
	gpueb_mbox_pin_send = NULL; rejected(unbound, -EINVAL);
	ts_mbox = 2; rejected(unbound, -EINVAL);
	ts_mbox = U32_MAX; rejected(unbound, -EINVAL);
	pins[2].mbox = 0; rejected(unbound, -ERANGE);
	pins[2].offset = 13; rejected(unbound, -ERANGE);
	pins[2].msg_size = 3; rejected(unbound, -ERANGE);
	pins[2].msg_size = U32_MAX; rejected(unbound, -ERANGE);
	info[1].slot = 15; rejected(unbound, -ERANGE);
	info[1].slot = 11; rejected(unbound, -ERANGE);
	info[1].enable = false; rejected(unbound, -ENODEV);
	info[1].base = NULL; rejected(unbound, -ENODEV);
	info[1].base = ERR_PTR(-ENOMEM); rejected(unbound, -ENODEV);
	fail_work = true;
	CHECK(gpueb_timesync_init(unbound) == -ENOMEM);
	CHECK(!timesync_owner && !timesync_ctx.enabled && !timesync_workqueue);
	fail_work = false;
	fail_action = true;
	CHECK(gpueb_timesync_init(unbound) == -ENOMEM);
	CHECK(!timesync_owner && !timesync_ctx.enabled && !timesync_workqueue);
	CHECK(!atomic_read(&writes) && !hrtimer_active(&timesync_refresh_timer));
	fail_action = false;
	init_write_faults(unbound);
	platform_device_put(unbound);
	ret = platform_driver_register(&ram_driver);
	if (ret)
		return ret;
	pdev = attach();
	if (IS_ERR(pdev)) {
		ret = PTR_ERR(pdev);
		goto unregister;
	}
	CHECK(atomic_read(&writes) == 4 && !timesync_suspended);
	CHECK(atomic_read(&byte_copies) == 4 && info[1].record.write_count == 4);
	/* All bytes and both version headers must survive the real provider. */
	ram[11] = 0x5a5a5a5a;
	ram[16] = 0xa5a5a5a5;
	spin_lock_irqsave(&timesync_ctx.lock, flags);
	gpueb_ts_update(0, 0x0123456789abcdefULL, 0x023456789abcdef0ULL);
	spin_unlock_irqrestore(&timesync_ctx.lock, flags);
	CHECK((ram[12] & 0x0fffffff) == 0x01234567);
	CHECK(ram[13] == 0x89abcdef);
	CHECK((ram[14] & 0x0fffffff) == 0x02345678);
	CHECK(ram[15] == 0x9abcdef0);
	CHECK((ram[12] & timesync_header_ver_mask) ==
	      (ram[14] & timesync_header_ver_mask));
	CHECK(ram[11] == 0x5a5a5a5a && ram[16] == 0xa5a5a5a5);
	CHECK(atomic_read(&byte_copies) == 8 && info[1].record.write_count == 8);
	/* Also exercise the provider's default word-copy path. */
	gpueb_mboxdev.memcpy_to_tiny = NULL;
	spin_lock_irqsave(&timesync_ctx.lock, flags);
	gpueb_ts_update(0, 0x023456789abcdef0ULL, 0x0123456789abcdefULL);
	spin_unlock_irqrestore(&timesync_ctx.lock, flags);
	CHECK(ram[13] == 0x9abcdef0 && ram[15] == 0x89abcdef);
	CHECK(atomic_read(&byte_copies) == 8 && info[1].record.write_count == 12);
	CHECK(ram[11] == 0x5a5a5a5a && ram[16] == 0xa5a5a5a5);
	gpueb_mboxdev.memcpy_to_tiny = ram_copy;
	direct_and_pm_write_faults();
	CHECK(gpueb_timesync_init(pdev) == -EBUSY);
	CHECK(hrtimer_active(&timesync_refresh_timer));
	gpueb_timesync_suspend();
	CHECK(timesync_suspended && !hrtimer_active(&timesync_refresh_timer));
	CHECK((ram[12] & TIMESYNC_HEADER_FREEZE) && (ram[14] & TIMESYNC_HEADER_FREEZE));
	before = atomic_read(&writes);
	gpueb_timesync_suspend();
	msleep(20);
	CHECK(atomic_read(&writes) == before);
	/* Shorten only the test instance to execute real timer/work callbacks. */
	spin_lock_irqsave(&timesync_ctx.lock, flags);
	timesync_ctx.wrap_kt = ms_to_ktime(10);
	spin_unlock_irqrestore(&timesync_ctx.lock, flags);
	gpueb_timesync_resume();
	CHECK(!timesync_suspended && hrtimer_active(&timesync_refresh_timer));
	CHECK(!(ram[12] & TIMESYNC_HEADER_FREEZE) && !(ram[14] & TIMESYNC_HEADER_FREEZE));
	CHECK(wait_event_timeout(write_wait, atomic_read(&writes) >= before + 8,
				 msecs_to_jiffies(3000)) > 0);
	queue_work(timesync_workqueue, &timesync_ctx.work);
	detached(pdev);

	g_ghpm_support = 1;
	before = atomic_read(&writes);
	pdev = attach();
	if (IS_ERR(pdev)) {
		ret = PTR_ERR(pdev);
		goto unregister;
	}
	CHECK(need_sync && atomic_read(&writes) == before);
	gpueb_timesync_update();
	CHECK(!need_sync && atomic_read(&writes) == before + 4);
	deferred_write_faults();
	before = atomic_read(&writes);
	gpueb_timesync_suspend();
	CHECK(need_sync && atomic_read(&writes) == before);
	gpueb_timesync_update();
	CHECK(!need_sync && (ram[12] & TIMESYNC_HEADER_FREEZE));
	gpueb_timesync_resume();
	CHECK(need_sync);
	gpueb_timesync_update();
	CHECK(!need_sync && !(ram[14] & TIMESYNC_HEADER_FREEZE));
	updater = kthread_run(atomic_updater, NULL, "gpueb-timesync-test");
	CHECK(!IS_ERR(updater));
	gpueb_timesync_suspend();
	detached(pdev);
	if (!IS_ERR(updater))
		kthread_stop(updater);
	CHECK(!atomic_read(&bad_writes));
	CHECK(atomic_read(&writes) >= 24);
	CHECK(!timesync_owner && !timesync_ctx.enabled);
	ret = failures ? -EINVAL : 0;
unregister:
	platform_driver_unregister(&ram_driver);
	pr_info("GPUEB-TIMESYNC done cases=%u failures=%u writes=%d\n", cases, failures, atomic_read(&writes));
	return ret;
}

static void __exit gpueb_timesync_test_exit(void)
{
}

module_init(gpueb_timesync_test_init);
module_exit(gpueb_timesync_test_exit);
MODULE_LICENSE("GPL");
