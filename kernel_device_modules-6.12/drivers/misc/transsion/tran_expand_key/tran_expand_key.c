// SPDX-License-Identifier: GPL-2.0-only
/* Owner-supplied V908 key gesture and long-press state machines for 6.12.
 * Experimental DT only: these paths can intentionally crash/reboot the device.
 * No stock private offsets or unowned PMIC globals are used.
 */
#include <linux/device.h>
#include <linux/hrtimer.h>
#include <linux/input.h>
#include <linux/jiffies.h>
#include <linux/mfd/mt6363/registers.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/reboot.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/suspend.h>
#include <linux/sysrq.h>
#include <linux/workqueue.h>
#include <mt-plat/mrdump.h>
#include "tranlog.h"
#include "tran_expand_key.h"

#define HANG_ID "1003000004"
#define LPR_ID "1003000002"

struct expand_key {
	struct device *dev, *pmic;
	struct device_node *keypad;
	struct regmap *regmap;
	u32 deb_reg, deb_mask, rst_reg, rst_shift, saved_duration;
	struct mutex hw_lock;
	struct hrtimer hold_timer;
	struct workqueue_struct *wq;
	struct delayed_work config_work, power_work;
	struct work_struct hang_work;
	struct notifier_block cloud;
	struct input_handler input;
	unsigned long ready_at;
	u64 hold_deadline, hold_done_at, release_at, power_at, power_generation;
	unsigned int taps;
	int last_error;
	bool up, down, power, timer_armed, hold_done, tap_window;
	bool stopping, hang_disabled, lpr_enabled, lpr_hw_only, synced, restarting;
};

static DEFINE_SPINLOCK(key_lock);
static struct expand_key *key_device;

static void reset_gesture(struct expand_key *key)
{
	key->timer_armed = false;
	key->hold_done = false;
	key->tap_window = false;
	key->taps = 0;
}

static enum hrtimer_restart hold_expired(struct hrtimer *timer)
{
	struct expand_key *key = container_of(timer, struct expand_key, hold_timer);
	unsigned long flags;
	u64 now = ktime_get_ns();

	spin_lock_irqsave(&key_lock, flags);
	if (!key->stopping && !key->hang_disabled && key->timer_armed &&
	    key->up && key->down && now >= key->hold_deadline) {
		key->hold_done = true;
		key->hold_done_at = now;
		key->timer_armed = false;
	}
	spin_unlock_irqrestore(&key_lock, flags);
	return HRTIMER_NORESTART;
}

static void volume_event(struct expand_key *key, unsigned int code, bool pressed)
{
	u64 now = ktime_get_ns();
	bool *state = code == KEY_VOLUMEUP ? &key->up : &key->down;

	if (*state == pressed)
		return;
	*state = pressed;
	if (key->stopping || key->hang_disabled) {
		reset_gesture(key);
		return;
	}
	if (key->hold_done && !key->up && !key->down) {
		key->tap_window = now - key->hold_done_at <= 6 * NSEC_PER_SEC;
		key->hold_done = false;
		key->release_at = now;
		key->taps = 0;
	}
	if (key->tap_window) {
		if (key->down || now - key->release_at > 5 * NSEC_PER_SEC)
			reset_gesture(key);
		else if (code == KEY_VOLUMEUP && pressed && ++key->taps == 3) {
			reset_gesture(key);
			queue_work(key->wq, &key->hang_work);
		}
	}
	if (key->up && key->down && !key->timer_armed && !key->hold_done && !key->tap_window) {
		key->hold_deadline = now + 10 * NSEC_PER_SEC;
		key->timer_armed = true;
		hrtimer_start(&key->hold_timer, ns_to_ktime(key->hold_deadline), HRTIMER_MODE_ABS);
	} else if (!key->up || !key->down) {
		/* Invalidate instead of synchronously cancelling a locked callback. */
		key->timer_armed = false;
	}
}

void manual_hang_process(unsigned int code, unsigned short pressed)
{
	unsigned long flags;

	if (code != KEY_VOLUMEUP && code != KEY_VOLUMEDOWN)
		return;
	spin_lock_irqsave(&key_lock, flags);
	if (key_device)
		volume_event(key_device, code, !!pressed);
	spin_unlock_irqrestore(&key_lock, flags);
}
EXPORT_SYMBOL(manual_hang_process);

void manual_hang_process_volumedown_mt6983(unsigned int event)
{
	if (event == 0x31 || event == 0x34)
		manual_hang_process(KEY_VOLUMEDOWN, event == 0x31);
}
EXPORT_SYMBOL(manual_hang_process_volumedown_mt6983);

void tran_manual_hang_init(void)
{
	unsigned long flags;

	spin_lock_irqsave(&key_lock, flags);
	if (key_device && !key_device->stopping)
		reset_gesture(key_device);
	spin_unlock_irqrestore(&key_lock, flags);
}
EXPORT_SYMBOL(tran_manual_hang_init);

static void power_event(struct expand_key *key, bool pressed)
{
	if (key->stopping || key->power == pressed)
		return;
	key->power = pressed;
	key->power_generation++;
	key->synced = false;
	key->restarting = false;
	if (pressed) {
		key->power_at = ktime_get_ns();
		if (key->lpr_enabled && !key->lpr_hw_only)
			mod_delayed_work(key->wq, &key->power_work, 0);
	}
}

static void power_code(unsigned int event, unsigned int release)
{
	unsigned long flags;

	if (event != 0x30 && event != release)
		return;
	spin_lock_irqsave(&key_lock, flags);
	if (key_device)
		power_event(key_device, event == 0x30);
	spin_unlock_irqrestore(&key_lock, flags);
}

void lpr_trigger_mt6366(unsigned int event)
{
	power_code(event, 0x32);
}
EXPORT_SYMBOL(lpr_trigger_mt6366);

void lpr_trigger_mt6363(unsigned int event)
{
	power_code(event, 0x33);
}
EXPORT_SYMBOL(lpr_trigger_mt6363);

void lpr_work(struct work_struct *work)
{
	unsigned long flags;

	spin_lock_irqsave(&key_lock, flags);
	if (key_device && !key_device->stopping && key_device->power &&
	    key_device->lpr_enabled && !key_device->lpr_hw_only)
		mod_delayed_work(key_device->wq, &key_device->power_work, 0);
	spin_unlock_irqrestore(&key_lock, flags);
}
EXPORT_SYMBOL(lpr_work);

static bool power_valid(struct expand_key *key, u64 generation)
{
	return !key->stopping && key->power && key->lpr_enabled && !key->lpr_hw_only &&
		key->power_generation == generation;
}

static void power_poll(struct work_struct *work)
{
	struct expand_key *key = container_of(to_delayed_work(work), struct expand_key, power_work);
	unsigned long flags;
	u64 generation, elapsed;
	u32 deb;
	bool sync, restart;
	int ret;

	spin_lock_irqsave(&key_lock, flags);
	generation = key->power_generation;
	if (!power_valid(key, generation)) {
		spin_unlock_irqrestore(&key_lock, flags);
		return;
	}
	elapsed = ktime_get_ns() - key->power_at;
	sync = elapsed >= 5 * NSEC_PER_SEC && !key->synced;
	restart = key->restarting;
	if (sync)
		key->synced = true;
	spin_unlock_irqrestore(&key_lock, flags);
	if (sync)
		ksys_sync_helper();
	/* A slow sync or a release/repress must not restart a newer gesture. */
	spin_lock_irqsave(&key_lock, flags);
	if (!power_valid(key, generation)) {
		spin_unlock_irqrestore(&key_lock, flags);
		return;
	}
	elapsed = ktime_get_ns() - key->power_at;
	spin_unlock_irqrestore(&key_lock, flags);
	if (elapsed >= 7500 * NSEC_PER_MSEC) {
		mutex_lock(&key->hw_lock);
		ret = regmap_read(key->regmap, key->deb_reg, &deb);
		mutex_unlock(&key->hw_lock);
		if (ret || (deb & key->deb_mask)) {
			WRITE_ONCE(key->last_error, ret ?: -ECANCELED);
			return;
		}
		if (!restart)
			ksys_sync_helper();
		spin_lock_irqsave(&key_lock, flags);
		if (!power_valid(key, generation)) {
			spin_unlock_irqrestore(&key_lock, flags);
			return;
		}
		key->restarting = true;
		spin_unlock_irqrestore(&key_lock, flags);
		if (restart) {
			/* Real PMIC state was re-read after the final 200ms delay. */
			kernel_restart("Say Goodbye to the world ...");
			return;
		}
	}
	spin_lock_irqsave(&key_lock, flags);
	if (power_valid(key, generation))
		mod_delayed_work(key->wq, &key->power_work, msecs_to_jiffies(
			elapsed >= 7500 * NSEC_PER_MSEC ? 200 : 100));
	spin_unlock_irqrestore(&key_lock, flags);
}

static void manual_dump(struct work_struct *work)
{
	struct expand_key *key = container_of(work, struct expand_key, hang_work);
	unsigned long flags;
	bool enabled;

	spin_lock_irqsave(&key_lock, flags);
	enabled = !key->stopping && !key->hang_disabled;
	spin_unlock_irqrestore(&key_lock, flags);
	if (!enabled)
		return;
	/* The old monitor's manual thread ultimately invokes this same real
	 * mrdump reason. Its private 5.10 waitqueue and dump buffer are not reused.
	 */
	handle_sysrq('w');
	handle_sysrq('t');
	mrdump_common_die(AEE_REBOOT_MODE_HANG_DETECT, "manual key hang", NULL);
}

static void update_config(struct work_struct *work)
{
	struct expand_key *key = container_of(to_delayed_work(work), struct expand_key, config_work);
	char *hang = cloudengine_getStringByID(HANG_ID, "hang_cloud_enable");
	char *lpr = cloudengine_getStringByID(LPR_ID, "lpr_cloud_enable");
	bool hw_only = lpr && !strcmp(lpr, "false");
	unsigned long flags;
	int ret = 0;
	bool ready = time_after_eq(jiffies, key->ready_at);

	if (ready) {
		mutex_lock(&key->hw_lock);
		/* Stock PMIC operations change duration bits only: 0=8s, 1=11s. */
		ret = regmap_update_bits(key->regmap, key->rst_reg,
			3U << key->rst_shift, (hw_only ? 0U : 1U) << key->rst_shift);
		mutex_unlock(&key->hw_lock);
	}
	spin_lock_irqsave(&key_lock, flags);
	if (!key->stopping) {
		key->hang_disabled = hang && !strcmp(hang, "false");
		reset_gesture(key);
		key->power_generation++;
		key->synced = false;
		key->restarting = false;
		key->lpr_enabled = ready && !ret;
		key->lpr_hw_only = hw_only;
		key->last_error = ret;
		if (!ready) {
			unsigned long now = jiffies;

			mod_delayed_work(key->wq, &key->config_work,
				time_before(now, key->ready_at) ? key->ready_at - now : 0);
		} else if (key->lpr_enabled && !hw_only && key->power) {
			/* A configuration change must start a fresh safety window. */
			key->power_at = ktime_get_ns();
			mod_delayed_work(key->wq, &key->power_work, 0);
		}
	}
	spin_unlock_irqrestore(&key_lock, flags);
	kfree(hang);
	kfree(lpr);
}

static int config_changed(struct notifier_block *nb, unsigned long event, void *data)
{
	struct expand_key *key = container_of(nb, struct expand_key, cloud);
	const struct tranlog_config *config = data;
	unsigned long flags;

	if (!config || !config->id ||
	    (strcmp(config->id, HANG_ID) && strcmp(config->id, LPR_ID)))
		return NOTIFY_DONE;
	spin_lock_irqsave(&key_lock, flags);
	if (!key->stopping)
		mod_delayed_work(key->wq, &key->config_work, 0);
	spin_unlock_irqrestore(&key_lock, flags);
	cloudengine_feed_back(config->id, 1);
	return NOTIFY_OK;
}

static void expand_input_event(struct input_handle *handle, unsigned int type, unsigned int code, int value)
{
	struct expand_key *key = handle->private;
	unsigned long flags;

	if (type != EV_KEY || (value != 0 && value != 1))
		return;
	spin_lock_irqsave(&key_lock, flags);
	if (!key->stopping) {
		if (code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN)
			volume_event(key, code, value);
		else if (code == KEY_POWER && handle->dev->dev.parent == key->pmic)
			power_event(key, value);
	}
	spin_unlock_irqrestore(&key_lock, flags);
}

static int input_connect(struct input_handler *handler, struct input_dev *dev,
			 const struct input_device_id *id)
{
	struct expand_key *key = container_of(handler, struct expand_key, input);
	struct input_handle *handle;
	int ret;

	if (dev->dev.parent != key->pmic &&
	    (!dev->dev.parent || dev->dev.parent->of_node != key->keypad))
		return -ENODEV;
	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return -ENOMEM;
	handle->dev = dev;
	handle->handler = handler;
	handle->name = "tran_expand_key";
	handle->private = key;
	ret = input_register_handle(handle);
	if (ret)
		goto free;
	ret = input_open_device(handle);
	if (!ret)
		return 0;
	input_unregister_handle(handle);
free:
	kfree(handle);
	return ret;
}

static void input_disconnect(struct input_handle *handle)
{
	struct expand_key *key = handle->private;
	unsigned long flags;

	input_close_device(handle);
	input_unregister_handle(handle);
	spin_lock_irqsave(&key_lock, flags);
	reset_gesture(key);
	key->up = false;
	key->down = false;
	power_event(key, false);
	spin_unlock_irqrestore(&key_lock, flags);
	kfree(handle);
}

static const struct input_device_id key_ids[] = {
	{ .flags = INPUT_DEVICE_ID_MATCH_EVBIT, .evbit = { BIT_MASK(EV_KEY) } }, { },
};

static void stop_key(struct expand_key *key)
{
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&key_lock, flags);
	key->stopping = true;
	if (key_device == key)
		key_device = NULL;
	spin_unlock_irqrestore(&key_lock, flags);
	hrtimer_cancel(&key->hold_timer);
	cancel_delayed_work_sync(&key->config_work);
	cancel_delayed_work_sync(&key->power_work);
	cancel_work_sync(&key->hang_work);
	destroy_workqueue(key->wq);
	ret = regmap_update_bits(key->regmap, key->rst_reg, 3U << key->rst_shift,
		key->saved_duration);
	if (ret)
		dev_err(key->dev, "PMIC duration restore failed: %d\n", ret);
}

static void put_pmic(void *data)
{
	put_device(data);
}

static void put_keypad(void *data)
{
	of_node_put(data);
}

static int expand_probe(struct platform_device *pdev)
{
	struct device_node *node;
	struct platform_device *pmic;
	struct device_link *link;
	struct expand_key *key;
	unsigned long flags;
	u32 saved;
	int ret;

	if (!of_property_read_bool(pdev->dev.of_node, "transsion,experimental-port"))
		return -EPERM;
	key = devm_kzalloc(&pdev->dev, sizeof(*key), GFP_KERNEL);
	if (!key)
		return -ENOMEM;
	key->dev = &pdev->dev;
	node = of_parse_phandle(pdev->dev.of_node, "mediatek,pmic-keys", 0);
	if (!node)
		return -EINVAL;
	if (of_device_is_compatible(node, "mediatek,mt6366-keys")) {
		key->deb_reg = 0x28;
		key->deb_mask = BIT(1);
		key->rst_reg = 0x14c;
		key->rst_shift = 12;
	} else if (of_device_is_compatible(node, "mediatek,mt6363-keys")) {
		key->deb_reg = MT6363_TOPSTATUS;
		key->deb_mask = BIT(1);
		key->rst_reg = MT6363_STRUP_CON12;
		key->rst_shift = 6;
	} else {
		of_node_put(node);
		return -EOPNOTSUPP;
	}
	pmic = of_find_device_by_node(node);
	of_node_put(node);
	if (!pmic)
		return -EPROBE_DEFER;
	key->pmic = &pmic->dev;
	ret = devm_add_action_or_reset(&pdev->dev, put_pmic, key->pmic);
	if (ret)
		return ret;
	link = device_link_add(&pdev->dev, key->pmic, DL_FLAG_AUTOREMOVE_CONSUMER);
	if (!link)
		return -ENOMEM;
	if (READ_ONCE(key->pmic->links.status) != DL_DEV_DRIVER_BOUND)
		return -EPROBE_DEFER;
	key->regmap = dev_get_regmap(key->pmic->parent, NULL);
	if (!key->regmap)
		return -EPROBE_DEFER;
	key->keypad = of_parse_phandle(pdev->dev.of_node, "mediatek,keypad", 0);
	if (!key->keypad)
		return -EINVAL;
	ret = devm_add_action_or_reset(&pdev->dev, put_keypad, key->keypad);
	if (ret)
		return ret;
	ret = regmap_read(key->regmap, key->rst_reg, &saved);
	if (ret)
		return ret;
	key->saved_duration = saved & (3U << key->rst_shift);
	mutex_init(&key->hw_lock);
	hrtimer_init(&key->hold_timer, CLOCK_MONOTONIC, HRTIMER_MODE_ABS);
	key->hold_timer.function = hold_expired;
	INIT_DELAYED_WORK(&key->config_work, update_config);
	INIT_DELAYED_WORK(&key->power_work, power_poll);
	INIT_WORK(&key->hang_work, manual_dump);
	key->wq = alloc_ordered_workqueue("tran_expand_key", WQ_MEM_RECLAIM);
	if (!key->wq)
		return -ENOMEM;
	key->ready_at = jiffies + msecs_to_jiffies(5000);
	key->cloud.notifier_call = config_changed;
	key->input = (struct input_handler) {
		.name = "tran_expand_key", .event = expand_input_event,
		.connect = input_connect, .disconnect = input_disconnect, .id_table = key_ids,
	};
	spin_lock_irqsave(&key_lock, flags);
	ret = key_device ? -EBUSY : 0;
	if (!ret)
		key_device = key;
	spin_unlock_irqrestore(&key_lock, flags);
	if (ret) {
		destroy_workqueue(key->wq);
		return ret;
	}
	ret = register_cloudengine_notifier(&key->cloud);
	if (ret)
		goto stop;
	ret = input_register_handler(&key->input);
	if (ret)
		goto unregister;
	platform_set_drvdata(pdev, key);
	queue_delayed_work(key->wq, &key->config_work, 0);
	return 0;
unregister:
	unregister_cloudengine_notifier(&key->cloud);
stop:
	stop_key(key);
	return ret;
}

static void expand_remove(struct platform_device *pdev)
{
	struct expand_key *key = platform_get_drvdata(pdev);
	unsigned long flags;

	spin_lock_irqsave(&key_lock, flags);
	key->stopping = true;
	key_device = NULL;
	spin_unlock_irqrestore(&key_lock, flags);
	input_unregister_handler(&key->input);
	unregister_cloudengine_notifier(&key->cloud);
	stop_key(key);
}

static const struct of_device_id expand_match[] = {
	{ .compatible = "transsion,x6833b-expand-key" }, { },
};
MODULE_DEVICE_TABLE(of, expand_match);

static struct platform_driver expand_driver = {
	.probe = expand_probe, .remove = expand_remove,
	.driver = { .name = "tran_expand_key", .of_match_table = expand_match },
};
module_platform_driver(expand_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Experimental X6833B manual-hang and PMIC long-press policy");
