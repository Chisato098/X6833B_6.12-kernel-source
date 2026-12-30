// SPDX-License-Identifier: GPL-2.0-only
/* X6833B V908 fingerprint control port. REE is used ONLY for pre-publication
 * identification. Image processing/authentication remains with the actual TEE
 * and its unmodified secure client. No raw sensor, synthetic ID or auth bypass.
 */
#include <linux/compat.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netlink.h>
#include <linux/of.h>
#include <linux/pm_runtime.h>
#include <linux/pm_wakeup.h>
#include <linux/poll.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/spi/spi.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <net/sock.h>
#include "mtk_disp_notify.h"
#include "tran_fp_ioctl.h"
#include "tran_fp_protocol.h"

enum fp_event { FP_IRQ = 1, FP_BLACK, FP_UNBLACK, FP_HBM, FP_EVENTS };
struct tran_fp {
	struct kref ref;
	struct mutex lock;
	spinlock_t event_lock;
	struct spi_device *spi;
	struct device *controller;
	struct regulator *vdd;
	struct gpio_desc *reset, *irq_gpio;
	struct input_dev *input;
	struct wakeup_source *wake;
	struct miscdevice misc;
	struct notifier_block display;
	struct kobject *kobject;
	struct sock *netlink;
	struct work_struct events;
	struct fasync_struct *async;
	wait_queue_head_t wait;
	struct tran_fp_identity identity;
	unsigned long pending;
	kuid_t owner_uid;
	u32 portid;
	unsigned int irq;
	bool powered, clocked, reset_released, irq_requested, irq_enabled, irq_wake;
	bool ready, stopping, opened, suspended, canceled, report_blank, screen_known, screen_on;
	bool misc_registered, display_registered, group_created;
	u64 irq_sequence, screen_sequence;
};
struct fp_file { struct tran_fp *fp; u64 irq_sequence, screen_sequence; };
static DEFINE_MUTEX(singleton_lock);
static struct tran_fp *singleton;

static void fp_free(struct kref *ref)
{
	struct tran_fp *fp = container_of(ref, struct tran_fp, ref);
	kfree(fp);
}
static int fp_clock(struct tran_fp *fp, bool enabled)
{
	int ret;
	if (fp->clocked == enabled) return 0;
	if (enabled) {
		if (!fp->powered) return -EHOSTDOWN;
		ret = pm_runtime_resume_and_get(fp->controller);
		if (ret < 0) return ret;
	} else {
		pm_runtime_mark_last_busy(fp->controller);
		ret = pm_runtime_put_autosuspend(fp->controller);
		/* A runtime suspend failure does not retain this usage reference. */
		fp->clocked = false;
		return ret < 0 ? ret : 0;
	}
	fp->clocked = enabled;
	return 0;
}
static int fp_reset_level(struct tran_fp *fp, bool asserted)
{
	int ret = gpiod_direction_output(fp->reset, asserted);
	if (!ret) {
		ret = gpiod_get_value_cansleep(fp->reset);
		if (ret >= 0) ret = !!ret == asserted ? 0 : -EIO;
	}
	fp->reset_released = !ret && !asserted;
	return tran_fp_status(ret);
}
static int fp_reset(void *data, u32 low_us, u32 high_us)
{
	struct tran_fp *fp = data;
	int ret;
	if (!fp->powered) return -EHOSTDOWN;
	if (!low_us || low_us > 100000 || !high_us || high_us > 100000) return -ERANGE;
	ret = fp_reset_level(fp, true);
	if (!ret) {
		usleep_range(low_us, low_us + 500);
		ret = fp_reset_level(fp, false);
		if (!ret) usleep_range(high_us, high_us + 500);
	}
	return ret;
}
static int fp_irq_disable(struct tran_fp *fp)
{
	if (fp->irq_requested && fp->irq_enabled) {
		disable_irq(fp->irq); fp->irq_enabled = false;
	}
	return 0;
}
static int fp_power(struct tran_fp *fp, bool enabled)
{
	int ret, cleanup;
	if (fp->powered == enabled)
		return enabled && !fp->reset_released ? fp_reset(fp, 10000, 10000) : 0;
	if (enabled) {
		ret = tran_fp_status(regulator_enable(fp->vdd));
		if (ret) return ret;
		fp->powered = true;
		usleep_range(10000, 11000);
		ret = fp_reset(fp, 10000, 10000);
		if (!ret) return 0;
		cleanup = tran_fp_status(regulator_disable(fp->vdd));
		if (!cleanup) fp->powered = false;
		else dev_err(&fp->spi->dev, "reset rollback power-off failed: %d\n", cleanup);
		return ret;
	}
	fp_irq_disable(fp);
	ret = fp_reset_level(fp, true);
	cleanup = tran_fp_status(regulator_disable(fp->vdd));
	if (!cleanup) fp->powered = false;
	return ret ?: cleanup;
}
static int fp_identification_transfer(void *data, const u8 *tx, u8 *rx, unsigned int bytes)
{
	struct tran_fp *fp = data;
	struct spi_transfer transfer = { .len = bytes, .bits_per_word = 8, .speed_hz = 1000000 };
	u8 *tx_buffer, *rx_buffer;
	int ret;
	if (fp->ready || fp->opened || fp->stopping || !fp->powered || !fp->clocked) return -EPERM;
	if (!bytes || bytes > 7) return -EINVAL;
	/* Protocol callers may use stack data; SPI DMA must never map that stack. */
	/* Separate cacheline-aligned allocations: an rx DMA mapping must not
	 * invalidate cachelines shared with a simultaneously mapped tx buffer.
	 */
	tx_buffer = kmemdup(tx, bytes, GFP_KERNEL);
	if (!tx_buffer) return -ENOMEM;
	rx_buffer = kzalloc(bytes, GFP_KERNEL);
	if (!rx_buffer) { kfree(tx_buffer); return -ENOMEM; }
	transfer.tx_buf = tx_buffer; transfer.rx_buf = rx_buffer;
	ret = tran_fp_status(spi_sync_transfer(fp->spi, &transfer, 1));
	if (!ret) memcpy(rx, rx_buffer, bytes);
	kfree(rx_buffer); kfree(tx_buffer);
	return ret;
}

static void fp_queue(struct tran_fp *fp, enum fp_event event)
{
	unsigned long flags;
	spin_lock_irqsave(&fp->event_lock, flags);
	if (!fp->stopping) {
		if (event == FP_IRQ) fp->irq_sequence++;
		/* Work may coalesce rapid panel changes, but it must never report
		 * BLACK then UNBLACK when the actual latest state is BLACK.
		 */
		if (event == FP_BLACK || event == FP_UNBLACK)
			fp->pending &= ~(BIT(FP_BLACK) | BIT(FP_UNBLACK));
		fp->pending |= BIT(event);
		schedule_work(&fp->events);
	}
	spin_unlock_irqrestore(&fp->event_lock, flags);
	wake_up_interruptible(&fp->wait);
}
static void fp_events(struct work_struct *work)
{
	struct tran_fp *fp = container_of(work, struct tran_fp, events);
	unsigned long pending, flags;
	unsigned int event;
	for (;;) {
		/* Consume only after taking the session lock. release/open clear
		 * pending under the same ordering, so no old event crosses reopen.
		 */
		mutex_lock(&fp->lock);
		spin_lock_irqsave(&fp->event_lock, flags);
		pending = fp->pending; fp->pending = 0;
		spin_unlock_irqrestore(&fp->event_lock, flags);
		if (!pending) { mutex_unlock(&fp->lock); return; }
		if (!fp->ready || fp->stopping) { mutex_unlock(&fp->lock); continue; }
		for (event = 1; event < FP_EVENTS; event++) if (pending & BIT(event)) {
			if (event == FP_HBM) {
				char *env[] = { "TRAN_FULL_HBM_EVENT=FULL_HBM_SET", NULL };
				kobject_uevent_env(&fp->spi->dev.kobj, KOBJ_CHANGE, env);
			} else if (fp->netlink && fp->opened && fp->portid) {
				struct sk_buff *skb = nlmsg_new(16, GFP_KERNEL);
				struct nlmsghdr *header;
				if (!skb) continue;
				header = nlmsg_put(skb, 0, 0, NLMSG_DONE, 16, 0);
				if (!header) { kfree_skb(skb); continue; }
				memset(nlmsg_data(header), 0, 16);
				*(u8 *)nlmsg_data(header) = event;
				netlink_unicast(fp->netlink, skb, fp->portid, MSG_DONTWAIT);
			}
		}
		mutex_unlock(&fp->lock);
	}
}
static void fp_netlink_receive(struct sk_buff *skb)
{
	struct tran_fp *fp;
	if (!skb || !nlmsg_ok(nlmsg_hdr(skb), skb->len)) return;
	mutex_lock(&singleton_lock);
	fp = singleton;
	if (fp) {
		mutex_lock(&fp->lock);
		/* Do not trust nlmsg_pid supplied in payload or accept another UID's
		 * registration. Access to the misc device remains subject to SELinux.
		 */
		if (fp->ready && !fp->stopping && fp->opened &&
		    uid_eq(NETLINK_CB(skb).creds.uid, fp->owner_uid))
			fp->portid = NETLINK_CB(skb).portid;
		mutex_unlock(&fp->lock);
	}
	mutex_unlock(&singleton_lock);
}
static irqreturn_t fp_interrupt(int irq, void *data)
{
	struct tran_fp *fp = data;
	__pm_wakeup_event(fp->wake, 1000);
	fp_queue(fp, FP_IRQ);
	kill_fasync(&fp->async, SIGIO, POLL_IN);
	return IRQ_HANDLED;
}
static int fp_irq_request(struct tran_fp *fp)
{
	int ret;
	if (!fp->powered || !fp->reset_released) return -EHOSTDOWN;
	if (fp->irq_requested) return 0;
	ret = request_threaded_irq(fp->irq, NULL, fp_interrupt,
		IRQF_TRIGGER_RISING | IRQF_ONESHOT | IRQF_NO_AUTOEN, "tran_fp", fp);
	if (ret) return ret;
	fp->irq_requested = true;
	ret = enable_irq_wake(fp->irq);
	if (ret) { free_irq(fp->irq, fp); fp->irq_requested = false; return ret; }
	fp->irq_wake = true;
	return 0;
}
static void fp_irq_free(struct tran_fp *fp)
{
	if (!fp->irq_requested) return;
	fp_irq_disable(fp);
	if (fp->irq_wake) disable_irq_wake(fp->irq);
	free_irq(fp->irq, fp);
	fp->irq_requested = fp->irq_enabled = fp->irq_wake = false;
}
static int fp_irq_enable(struct tran_fp *fp)
{
	int ret = fp_irq_request(fp);
	if (!ret && !fp->irq_enabled) { enable_irq(fp->irq); fp->irq_enabled = true; }
	return ret;
}
static int fp_display(struct notifier_block *nb, unsigned long event, void *data)
{
	struct tran_fp *fp = container_of(nb, struct tran_fp, display);
	int value;
	if (!data || event != MTK_DISP_EVENT_BLANK) return NOTIFY_DONE;
	value = *(int *)data;
	if (value != MTK_DISP_BLANK_UNBLANK && value != MTK_DISP_BLANK_POWERDOWN) return NOTIFY_DONE;
	mutex_lock(&fp->lock);
	if (fp->ready && !fp->stopping) {
		fp->screen_known = true; fp->screen_on = value == MTK_DISP_BLANK_UNBLANK;
		if (fp->report_blank && fp->screen_on) fp->screen_sequence++;
		fp_queue(fp, fp->screen_on ? FP_UNBLACK : FP_BLACK);
	}
	mutex_unlock(&fp->lock);
	return NOTIFY_OK;
}

void tran_fasync_for_lcm_full_HBM(void)
{
	mutex_lock(&singleton_lock);
	if (singleton) fp_queue(singleton, FP_HBM);
	mutex_unlock(&singleton_lock);
}
EXPORT_SYMBOL(tran_fasync_for_lcm_full_HBM);
/* The supplied stock export (.text 0x66c8) is literally a void no-op, not an
 * authentication result. Preserve exactly that signature/meaning.
 */
void yxy_test_func(void) { }
EXPORT_SYMBOL(yxy_test_func);

static int fp_open(struct inode *inode, struct file *file)
{
	struct tran_fp *fp = container_of(file->private_data, struct tran_fp, misc);
	struct fp_file *context = kzalloc(sizeof(*context), GFP_KERNEL);
	unsigned long flags;
	int ret = 0;
	if (!context) return -ENOMEM;
	mutex_lock(&fp->lock);
	if (!fp->ready || fp->stopping) ret = -ENODEV;
	else if (fp->opened) ret = -EBUSY;
	else {
		kref_get(&fp->ref); context->fp = fp;
		spin_lock_irqsave(&fp->event_lock, flags);
		context->irq_sequence = fp->irq_sequence;
		fp->pending = 0;
		spin_unlock_irqrestore(&fp->event_lock, flags);
		context->screen_sequence = fp->screen_sequence;
		fp->opened = true; fp->owner_uid = current_uid(); fp->portid = 0; fp->canceled = false;
		file->private_data = context;
	}
	mutex_unlock(&fp->lock);
	if (ret) kfree(context);
	return ret ?: nonseekable_open(inode, file);
}
static int fp_release(struct inode *inode, struct file *file)
{
	struct fp_file *context = file->private_data;
	struct tran_fp *fp = context->fp;
	unsigned long flags;
	unsigned int key;
	mutex_lock(&fp->lock);
	fasync_helper(-1, file, 0, &fp->async);
	if (!fp->stopping) {
		fp_irq_free(fp);
		if (fp_clock(fp, false)) dev_err(&fp->spi->dev, "close clock release failed\n");
		for_each_set_bit(key, fp->input->key, KEY_CNT) input_report_key(fp->input, key, 0);
		input_sync(fp->input);
	}
	spin_lock_irqsave(&fp->event_lock, flags); fp->pending = 0;
	spin_unlock_irqrestore(&fp->event_lock, flags);
	fp->opened = false; fp->portid = 0;
	mutex_unlock(&fp->lock);
	kref_put(&fp->ref, fp_free); kfree(context);
	return 0;
}
static __poll_t fp_poll(struct file *file, poll_table *wait)
{
	struct fp_file *context = file->private_data;
	struct tran_fp *fp = context->fp;
	u64 sequence;
	unsigned long flags;
	__poll_t result = 0;
	poll_wait(file, &fp->wait, wait);
	mutex_lock(&fp->lock);
	if (fp->stopping) result = EPOLLHUP | EPOLLERR;
	else if (fp->canceled) { result = EPOLLERR; fp->canceled = false; }
	else {
		spin_lock_irqsave(&fp->event_lock, flags); sequence = fp->irq_sequence;
		spin_unlock_irqrestore(&fp->event_lock, flags);
		if (sequence != context->irq_sequence) {
			result = EPOLLIN | EPOLLRDNORM; context->irq_sequence = sequence;
		}
		if (context->screen_sequence != fp->screen_sequence) {
			result |= EPOLLIN | EPOLLHUP; context->screen_sequence = fp->screen_sequence;
		}
	}
	mutex_unlock(&fp->lock);
	return result;
}
static int fp_fasync(int fd, struct file *file, int mode)
{
	struct tran_fp *fp = ((struct fp_file *)file->private_data)->fp;
	int ret;
	mutex_lock(&fp->lock);
	ret = fp->stopping ? -ENODEV : fasync_helper(fd, file, mode, &fp->async);
	mutex_unlock(&fp->lock);
	return ret;
}
static int fp_key(struct tran_fp *fp, u32 key, int value)
{
	if (value != 0 && value != 1) return -EINVAL;
	if (key != KEY_HOME && key != KEY_BACK && key != KEY_MENU && key != KEY_POWER &&
	    key != KEY_CAMERA && key != KEY_UP && key != KEY_DOWN && key != KEY_LEFT &&
	    key != KEY_RIGHT && key != KEY_ENTER && key != KEY_WAKEUP && key != 254 &&
	    key != KEY_VOLUMEDOWN && key != KEY_VOLUMEUP && key != KEY_CHAT && key != KEY_SEARCH)
		return -EINVAL;
	input_report_key(fp->input, key, value); input_sync(fp->input);
	return 0;
}
static int fp_goodix_key(struct tran_fp *fp, const struct tran_fp_key *key)
{
	/* V908 .text 2648..26cc: this is a vendor enum, NOT a Linux keycode.
	 * HOME(1) becomes common enum 16, which stock reports as literal 254.
	 * POWER(2)/CAMERA(5) pulse on value 1 and ignore a following release.
	 */
	u32 code;
	int ret;
	if (key->value != 0 && key->value != 1) return -EINVAL;
	switch (key->key) {
	case 1: return fp_key(fp, 254, key->value);
	case 2: code = KEY_POWER; break;
	case 5: code = KEY_CAMERA; break;
	case 3: case 4: return -EOPNOTSUPP;
	default: return -EINVAL;
	}
	if (!key->value) return 0;
	ret = fp_key(fp, code, 1);
	return ret ?: fp_key(fp, code, 0);
}
static int fp_goodix_nav(struct tran_fp *fp, u32 event)
{
	static const u32 codes[] = { KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT,
		KEY_VOLUMEDOWN, KEY_CHAT, KEY_SEARCH, KEY_VOLUMEUP };
	int ret;
	/* Finger up/down (1/2) carry no input key in the supplied module. */
	if (event == 1 || event == 2) return 0;
	if (event < 3 || event > 10) return -EINVAL;
	ret = fp_key(fp, codes[event - 3], 1);
	return ret ?: fp_key(fp, codes[event - 3], 0);
}
static long fp_ioctl(struct file *file, unsigned int command, unsigned long argument)
{
	struct tran_fp *fp = ((struct fp_file *)file->private_data)->fp;
	void __user *user = (void __user *)argument;
	struct tran_fp_chip_info chip;
	struct tran_fp_key key;
	u32 value;
	u8 route = 30;
	int ret = 0;
	mutex_lock(&fp->lock);
	if (!fp->ready || fp->stopping) { ret = -ENODEV; goto out; }
	if (fp->suspended) { ret = -EHOSTDOWN; goto out; }
	/* Vendor commands must not activate a different vendor's IRQ/event ABI. */
	if ((_IOC_TYPE(command) == 'g' && fp->identity.vendor != TRAN_FP_GOODIX) ||
	    (_IOC_TYPE(command) == 0xf0 && fp->identity.vendor != TRAN_FP_CHIPONE) ||
	    (_IOC_TYPE(command) == 's' && fp->identity.vendor != TRAN_FP_SILEAD)) { ret = -ENOTTY; goto out; }
	switch (command) {
	case TRAN_GF_INIT:
		if (copy_to_user(user, &route, sizeof(route))) { ret = -EFAULT; break; }
		ret = fp_irq_request(fp); break;
	case TRAN_CF(0): ret = fp_irq_request(fp); break;
	case TRAN_GF_EXIT: case TRAN_GF_REMOVE: case TRAN_CF(1): case TRAN_CF(12): case TRAN_SIF_DEINIT:
		fp_irq_free(fp); ret = fp_clock(fp, false); break;
	case TRAN_GF_RESET: case TRAN_CF(2): ret = fp_reset(fp, 10000, 10000); break;
	case TRAN_GF_IRQ_ON: case TRAN_CF(3): case TRAN_SIF_IRQ_ON: ret = fp_irq_enable(fp); break;
	case TRAN_GF_IRQ_OFF: case TRAN_CF(4): case TRAN_SIF_IRQ_OFF: ret = fp_irq_disable(fp); break;
	case TRAN_GF_CLOCK_ON: case TRAN_CF(7): case TRAN_SIF_CLOCK_ON: ret = fp_clock(fp, true); break;
	case TRAN_GF_CLOCK_OFF: case TRAN_CF(6): case TRAN_SIF_CLOCK_OFF: ret = fp_clock(fp, false); break;
	case TRAN_GF_POWER_ON: case TRAN_CF(8): ret = fp_power(fp, true); break;
	case TRAN_GF_POWER_OFF: case TRAN_CF(9):
		ret = fp_clock(fp, false); ret = fp_power(fp, false) ?: ret; break;
	case TRAN_GF_SLEEP: fp_irq_disable(fp); ret = fp_reset_level(fp, true); break;
	case TRAN_GF_FW:
		/* A zero-initialized need_update flag is not firmware evidence. */
		ret = -EOPNOTSUPP; break;
	case TRAN_GF_INFO:
		if (copy_from_user(&chip, user, sizeof(chip))) ret = -EFAULT;
		/* Metadata from the secure client never overrides detected identity. */
		break;
	case TRAN_GF_KEY:
		ret = copy_from_user(&key, user, sizeof(key)) ? -EFAULT : fp_goodix_key(fp, &key); break;
	case TRAN_GF_NAV:
		if (copy_from_user(&value, user, sizeof(value))) { ret = -EFAULT; break; }
		ret = fp_goodix_nav(fp, value);
		break;
	case TRAN_CF(5):
		ret = gpiod_get_value_cansleep(fp->irq_gpio);
		if (ret >= 0) { value = ret; ret = copy_to_user(user, &value, sizeof(value)) ? -EFAULT : 0; }
		break;
	case TRAN_CF(13): fp->canceled = true; wake_up_interruptible(&fp->wait); break;
	case TRAN_CF(19):
		if (!fp->screen_known) { ret = -ENODATA; break; }
		value = fp->screen_on;
		ret = copy_to_user(user, &value, sizeof(value)) ? -EFAULT : 0; break;
	case TRAN_CF(21):
		if (copy_from_user(&value, user, sizeof(value))) ret = -EFAULT;
		else if (value > 1) ret = -EINVAL;
		else fp->report_blank = value;
		break;
	case TRAN_SIF_IRQ_CLEAR:
		{
			struct fp_file *context = file->private_data;
			unsigned long flags;
			spin_lock_irqsave(&fp->event_lock, flags); context->irq_sequence = fp->irq_sequence;
			spin_unlock_irqrestore(&fp->event_lock, flags);
		}
		break;
	case TRAN_SIF_IRQ_STATUS:
		ret = gpiod_get_value_cansleep(fp->irq_gpio);
		if (ret >= 0) { route = ret; ret = copy_to_user(user, &route, sizeof(route)) ? -EFAULT : 0; }
		break;
	case TRAN_SIF_SCREEN_STATUS:
		if (!fp->screen_known) { ret = -ENODATA; break; }
		route = fp->screen_on;
		ret = copy_to_user(user, &route, sizeof(route)) ? -EFAULT : 0;
		break;
	case TRAN_SIF_INIT: case TRAN_SIF_WAIT_IRQ:
		/* Secure-client resource layout / blocking handshake is not yet
		 * validated; never return an invented successful initialization.
		 */
		ret = -EOPNOTSUPP; break;
	default: ret = -ENOTTY;
	}
out:
	mutex_unlock(&fp->lock);
	return ret;
}
#ifdef CONFIG_COMPAT
static long fp_compat_ioctl(struct file *file, unsigned int command, unsigned long arg)
{
	/* All supported layouts have fixed-width scalars and no embedded pointers. */
	return fp_ioctl(file, command, (unsigned long)compat_ptr(arg));
}
#endif
static const struct file_operations fp_operations = {
	.owner = THIS_MODULE, .open = fp_open, .release = fp_release, .poll = fp_poll,
	.fasync = fp_fasync, .unlocked_ioctl = fp_ioctl, .llseek = noop_llseek,
#ifdef CONFIG_COMPAT
	.compat_ioctl = fp_compat_ioctl,
#endif
};

static ssize_t vendor_name_show(struct kobject *kobject, struct kobj_attribute *attr, char *buf)
{
	ssize_t ret = -ENODEV;
	mutex_lock(&singleton_lock);
	if (singleton && READ_ONCE(singleton->ready) && singleton->kobject == kobject)
		ret = sysfs_emit(buf, "%s\n", singleton->identity.name);
	mutex_unlock(&singleton_lock);
	return ret;
}
static ssize_t ic_name_show(struct kobject *kobject, struct kobj_attribute *attr, char *buf)
{
	ssize_t ret = -ENODEV;
	mutex_lock(&singleton_lock);
	if (singleton && READ_ONCE(singleton->ready) && singleton->kobject == kobject)
		ret = sysfs_emit(buf, "%s\n", singleton->identity.chip);
	mutex_unlock(&singleton_lock);
	return ret;
}
static struct kobj_attribute vendor_name_attr = __ATTR_RO(vendor_name);
static struct kobj_attribute ic_name_attr = __ATTR_RO(ic_name);
static struct attribute *fp_attrs[] = { &vendor_name_attr.attr, &ic_name_attr.attr, NULL };
static const struct attribute_group fp_group = { .attrs = fp_attrs };

static void fp_cleanup(void *data)
{
	struct tran_fp *fp = data;
	unsigned long flags;
	mutex_lock(&singleton_lock);
	if (singleton == fp) singleton = NULL;
	mutex_lock(&fp->lock);
	spin_lock_irqsave(&fp->event_lock, flags);
	fp->stopping = true; fp->ready = false;
	spin_unlock_irqrestore(&fp->event_lock, flags);
	fp_irq_free(fp);
	mutex_unlock(&fp->lock);
	mutex_unlock(&singleton_lock);
	wake_up_interruptible(&fp->wait);
	if (fp->misc_registered) misc_deregister(&fp->misc);
	if (fp->display_registered) mtk_disp_notifier_unregister(&fp->display);
	cancel_work_sync(&fp->events);
	if (fp->netlink) netlink_kernel_release(fp->netlink);
	if (fp->kobject) {
		if (fp->group_created) sysfs_remove_group(fp->kobject, &fp_group);
		kobject_put(fp->kobject);
	}
	mutex_lock(&fp->lock);
	if (fp_clock(fp, false)) dev_err(&fp->spi->dev, "remove clock release failed\n");
	if (fp_power(fp, false)) dev_err(&fp->spi->dev, "fingerprint power-off failed\n");
	mutex_unlock(&fp->lock);
	if (fp->input) input_unregister_device(fp->input);
	if (fp->wake) wakeup_source_unregister(fp->wake);
	kref_put(&fp->ref, fp_free);
}
static int fp_probe_resources(struct spi_device *spi)
{
	static const char *const vendor_properties[] = { "goodix", "chipone", "silead" };
	static const unsigned int keys[] = { KEY_HOME, KEY_BACK, KEY_MENU, KEY_POWER, KEY_CAMERA,
		KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_ENTER, KEY_WAKEUP, 254,
		KEY_VOLUMEDOWN, KEY_VOLUMEUP, KEY_CHAT, KEY_SEARCH };
	struct netlink_kernel_cfg netlink = { .input = fp_netlink_receive };
	struct tran_fp_transport transport;
	struct tran_fp *fp;
	u32 voltage;
	unsigned int i, vendor;
	int ret, actual;
	if (!device_property_read_bool(&spi->dev, "transsion,experimental-port")) return -EPERM;
	if (spi->max_speed_hz < 1000000 || !spi->controller->dev.parent) return -EINVAL;
	ret = device_property_read_u32(&spi->dev, "transsion,fp-vdd-microvolt", &voltage);
	if (ret || voltage < 1800000 || voltage > 3300000) return ret ?: -ERANGE;
	fp = kzalloc(sizeof(*fp), GFP_KERNEL); if (!fp) return -ENOMEM;
	kref_init(&fp->ref); mutex_init(&fp->lock); spin_lock_init(&fp->event_lock);
	init_waitqueue_head(&fp->wait); INIT_WORK(&fp->events, fp_events);
	fp->spi = spi; fp->controller = spi->controller->dev.parent;
	fp->reset = devm_gpiod_get(&spi->dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(fp->reset)) { ret = PTR_ERR(fp->reset); goto free; }
	fp->irq_gpio = devm_gpiod_get(&spi->dev, "irq", GPIOD_IN);
	if (IS_ERR(fp->irq_gpio)) { ret = PTR_ERR(fp->irq_gpio); goto free; }
	ret = gpiod_to_irq(fp->irq_gpio); if (ret <= 0) { ret = ret ?: -EINVAL; goto free; }
	fp->irq = ret;
	fp->vdd = devm_regulator_get(&spi->dev, "vmch");
	if (IS_ERR(fp->vdd)) { ret = PTR_ERR(fp->vdd); goto free; }
	/* Consume the board-owned fixed voltage, never select a DT maximum or
	 * reach through regulator internals to program a shared calibration rail.
	 */
	actual = regulator_get_voltage(fp->vdd);
	if (actual < 0 || actual != voltage) { ret = actual < 0 ? actual : -ERANGE; goto free; }
	spi->mode = SPI_MODE_0; spi->bits_per_word = 8;
	ret = spi_setup(spi); if (ret) goto free;
	mutex_lock(&singleton_lock);
	ret = singleton ? -EBUSY : 0;
	if (!ret) singleton = fp;
	mutex_unlock(&singleton_lock);
	if (ret) goto free;
	/* Every subsequent failure shares the same complete unwind. */
	ret = devm_add_action_or_reset(&spi->dev, fp_cleanup, fp);
	if (ret) return ret;
	ret = fp_power(fp, true); if (ret) return ret;
	ret = fp_clock(fp, true); if (ret) return ret;
	transport = (struct tran_fp_transport){ .data = fp, .reset = fp_reset, .transfer = fp_identification_transfer };
	ret = -EOPNOTSUPP;
	for (vendor = 0; vendor < TRAN_FP_VENDORS; vendor++) {
		if (!device_property_read_bool(&spi->dev, vendor_properties[vendor])) continue;
		ret = tran_fp_identify(&transport, vendor, &fp->identity);
		if (!ret) break;
		if (ret != -ENODEV) return ret;
	}
	if (ret) return ret;
	ret = fp_clock(fp, false); if (ret) return ret;
	fp->wake = wakeup_source_register(&spi->dev, "tran_fp"); if (!fp->wake) return -ENOMEM;
	fp->input = input_allocate_device(); if (!fp->input) return -ENOMEM;
	fp->input->name = "tran_fp_input"; fp->input->dev.parent = &spi->dev;
	for (i = 0; i < ARRAY_SIZE(keys); i++) input_set_capability(fp->input, EV_KEY, keys[i]);
	ret = input_register_device(fp->input);
	if (ret) { input_free_device(fp->input); fp->input = NULL; return ret; }
	fp->netlink = netlink_kernel_create(&init_net, 30, &netlink); if (!fp->netlink) return -EADDRINUSE;
	fp->display.notifier_call = fp_display;
	ret = mtk_disp_notifier_register("FINGERPRINT", &fp->display); if (ret) return ret;
	fp->display_registered = true;
	fp->kobject = kobject_create_and_add("tran_fp", kernel_kobj); if (!fp->kobject) return -ENOMEM;
	ret = sysfs_create_group(fp->kobject, &fp_group); if (ret) return ret;
	fp->group_created = true;
	fp->misc = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR, .name = fp->identity.device,
		.fops = &fp_operations, .parent = &spi->dev, .mode = 0600 };
	ret = misc_register(&fp->misc); if (ret) return ret;
	fp->misc_registered = true;
	spi_set_drvdata(spi, fp);
	mutex_lock(&fp->lock); fp->ready = true; mutex_unlock(&fp->lock);
	return 0;
free:
	kref_put(&fp->ref, fp_free);
	return ret;
}
static int fp_probe(struct spi_device *spi)
{
	int ret = fp_probe_resources(spi);
	return ret ? dev_err_probe(&spi->dev, ret, "fingerprint owned initialization failed\n") : 0;
}
static void fp_shutdown(struct spi_device *spi)
{
	struct tran_fp *fp = spi_get_drvdata(spi);
	mutex_lock(&fp->lock); fp->ready = false; fp->suspended = true;
	fp_irq_free(fp); fp_clock(fp, false); fp_power(fp, false);
	mutex_unlock(&fp->lock);
	cancel_work_sync(&fp->events);
}
static int fp_suspend(struct device *dev)
{
	struct tran_fp *fp = dev_get_drvdata(dev);
	int ret = 0;
	mutex_lock(&fp->lock);
	/* Never remove a secure client's clock/power behind its back. */
	if (fp->clocked) ret = -EBUSY; else fp->suspended = true;
	mutex_unlock(&fp->lock);
	return ret;
}
static int fp_resume(struct device *dev)
{
	struct tran_fp *fp = dev_get_drvdata(dev);
	mutex_lock(&fp->lock); fp->suspended = false; mutex_unlock(&fp->lock);
	return 0;
}
static DEFINE_SIMPLE_DEV_PM_OPS(fp_pm, fp_suspend, fp_resume);
static const struct of_device_id fp_match[] = { { .compatible = "tran_fp" }, { } };
MODULE_DEVICE_TABLE(of, fp_match);
static const struct spi_device_id fp_ids[] = { { "tran_fp", 0 }, { } };
MODULE_DEVICE_TABLE(spi, fp_ids);
static struct spi_driver fp_driver = { .probe = fp_probe, .shutdown = fp_shutdown, .id_table = fp_ids,
	.driver = { .name = "tran_fp", .of_match_table = fp_match, .pm = pm_sleep_ptr(&fp_pm) } };
module_spi_driver(fp_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Experimental V908 fingerprint owned control/identification port; TEE authentication unchanged");
