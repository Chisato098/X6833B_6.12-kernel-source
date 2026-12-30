// SPDX-License-Identifier: GPL-2.0-only
/* Manual UFS maintenance for the MT6789 X6833B. */
#include <linux/device.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/suspend.h>
#include <scsi/scsi_device.h>
#include <ufs/ufshcd.h>
#include "x6833b_gc.h"

#define GC_SKHYNIX 0x01ad
#define GC_REVISION "A043"
#define GC_HOLD_MAX 60000

struct controller {
	struct device *dev;
	struct ufs_hba *hba;
	struct device *held;
	unsigned int hold_ms;
	bool enabled;
	bool automatic;
	bool running;
	bool suspended;
	bool direct;
	bool hid;
};

static DEFINE_MUTEX(binding);
static DEFINE_MUTEX(access);
static bool stopping;
static struct platform_device *service;
static struct controller ctrl;
enum operation { STATUS, START, STOP };
static void release_power(struct work_struct *work);
static DECLARE_DELAYED_WORK(power_work, release_power);

static bool supported(u16 maker, const char *revision)
{
	return maker == GC_SKHYNIX && revision && !memcmp(revision, GC_REVISION, 4);
}

#ifdef X6833B_GC_TEST
static int attach(struct device *dev, struct ufs_hba *hba);
#include "gc_ram.h"
#else
static void put_power(struct device *power)
{
	pm_runtime_put(power);
}
#endif

/* The W-LUN must stay awake for the requested hold, including after the
 * query itself. The controller mutex protects transfer of the single PM
 * reference to the delayed worker. Unbind always drains it.
 */
static void drop_power(void)
{
	if (ctrl.held) {
		put_power(ctrl.held);
		put_device(ctrl.held);
		ctrl.held = NULL;
	}
}

static unsigned long hold_until;

static void release_power(struct work_struct *work)
{
	unsigned long now;

	mutex_lock(&access);
	now = jiffies;
	if (ctrl.held && time_before(now, hold_until))
		mod_delayed_work(system_wq, &power_work, hold_until - now);
	else
		drop_power();
	mutex_unlock(&access);
}

static void hold_power(struct device *dev)
{
	unsigned long delay = msecs_to_jiffies(ctrl.hold_ms);

	drop_power();
	ctrl.held = get_device(dev);
	hold_until = jiffies + delay;
	mod_delayed_work(system_wq, &power_work, delay);
}

#ifndef X6833B_GC_TEST
static int begin_transfer(struct device **power)
{
	struct ufs_hba *hba = ctrl.hba;
	struct scsi_device *lu;
	int ret;

	if (!hba || down_trylock(&hba->host_sem))
		return -EBUSY;
	ret = -EAGAIN;
	if (hba->shutting_down || !hba->ufs_device_wlun || hba->eh_flags ||
	    hba->ufshcd_state != UFSHCD_STATE_OPERATIONAL)
		goto out;
	lu = scsi_device_lookup(hba->host, 0, 0, 0);
	if (!lu)
		goto out;
	ret = supported(hba->dev_info.wmanufacturerid, lu->rev) ? 0 : -EOPNOTSUPP;
	scsi_device_put(lu);
	if (ret)
		goto out;
	*power = &hba->ufs_device_wlun->sdev_gendev;
	ret = pm_runtime_resume_and_get(*power);
	if (!ret)
		return 0;
out:
	up(&hba->host_sem);
	return ret;
}

static void end_transfer(void)
{
	up(&ctrl.hba->host_sem);
}

static int attr_transfer(enum query_opcode op, enum attr_idn id, u32 *value)
{
	return ufshcd_query_attr_retry(ctrl.hba, op, id, 0, 0, value);
}

static int read_health(u8 *health)
{
	if (READ_ONCE(ctrl.hba->outstanding_reqs))
		return -EBUSY;
	return ufshcd_read_desc_param(ctrl.hba, QUERY_DESC_IDN_HEALTH, 0,
				       HEALTH_DESC_PARAM_EOL_INFO, health, 3);
}
#endif

static int transfer(enum operation op, u32 *status, u8 *lifetime)
{
	struct device *power;
	u8 health[3];
	u32 val = 0;
	int ret;

	ret = begin_transfer(&power);
	if (ret)
		return ret;
	/* The stock module uses JEDEC-reserved IDs 0x12 and 0x13 for a
	 * single manufacturer/revision pair. Never try them on other LUs.
	 */
	ret = attr_transfer(UPIU_QUERY_OPCODE_READ_ATTR, QUERY_ATTR_IDN_RESERVED3, &val);
	if (ret)
		goto put;
	if (op == STATUS) {
		*status = val;
		goto put;
	}
	if (op == START) {
		if (val) {
			ret = -EBUSY;
			goto put;
		}
		ret = read_health(health);
		if (ret)
			goto put;
		*lifetime = max(health[1], health[2]);
		if (health[0] != 1 || !*lifetime || *lifetime >= 10) {
			ret = -EOPNOTSUPP;
			goto put;
		}
	}
	val = op == START;
	ret = attr_transfer(UPIU_QUERY_OPCODE_WRITE_ATTR, QUERY_ATTR_IDN_RESERVED2, &val);
	if (!ret && op == START && ctrl.hold_ms) {
		hold_power(power);
		goto out;
	}
put:
	put_power(power);
out:
	end_transfer();
	return ret > 0 ? -EIO : ret;
}

static int query(enum operation op, u32 *status, u8 *lifetime, bool automatic)
{
	int ret;

	lockdep_assert_held(&access);
	if (!ctrl.dev)
		return -ENODEV;
	if (!ctrl.enabled || ctrl.suspended)
		return -EAGAIN;
	if (op != STATUS && ctrl.running && ctrl.automatic != automatic)
		return -EBUSY;
	if (op == STOP && !ctrl.running)
		return 0;
	ret = transfer(op, status, lifetime);
	if (ret)
		return ret;
	if (op == START) {
		ctrl.automatic = automatic;
		ctrl.running = true;
	} else if (op == STOP || !*status) {
		ctrl.running = false;
		if (op == STOP)
			drop_power();
	}
	return 0;
}

static int start_gc(u8 *lifetime)
{
	int ret;

	if (!lifetime)
		return -EINVAL;
	mutex_lock(&access);
	ret = query(START, NULL, lifetime, true);
	mutex_unlock(&access);
	return ret;
}

static int stop_gc(void)
{
	int ret;

	mutex_lock(&access);
	ret = query(STOP, NULL, NULL, true);
	mutex_unlock(&access);
	return ret;
}

static int get_status(u32 *status)
{
	int ret;

	if (!status)
		return -EINVAL;
	mutex_lock(&access);
	ret = query(STATUS, status, NULL, false);
	mutex_unlock(&access);
	return ret;
}

static const struct x6833b_gc_ops ops = {
	.start = start_gc,
	.stop = stop_gc,
	.status = get_status,
};

static ssize_t read_gc(char *buf, bool raw)
{
	u32 status;
	int ret;

	mutex_lock(&access);
	if (!ctrl.enabled) {
		ret = sysfs_emit(buf, "disabled\n");
	} else {
		ret = query(STATUS, &status, NULL, false);
		if (ret == -EOPNOTSUPP)
			ret = sysfs_emit(buf, "bkops\n");
		else if (!ret)
			ret = raw ? sysfs_emit(buf, "0x%08X\n", status) :
				sysfs_emit(buf, "%s\n", status ? "on" : "off");
	}
	mutex_unlock(&access);
	return ret;
}

static ssize_t manual_gc_status_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return read_gc(buf, true);
}
static DEVICE_ATTR_RO(manual_gc_status);

static ssize_t manual_gc_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return read_gc(buf, false);
}

static ssize_t manual_gc_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t len)
{
	u32 cmd;
	u8 lifetime;
	int ret = 0;

	if (kstrtouint(buf, 0, &cmd) || cmd > 3)
		return -EINVAL;
	mutex_lock(&access);
	if (cmd == 3) {
		ctrl.enabled = true;
	} else if (cmd == 2) {
		if (ctrl.running)
			ret = query(STOP, NULL, NULL, ctrl.automatic);
		if (!ret) {
			ctrl.enabled = false;
			drop_power();
		}
	} else {
		ret = query(cmd ? START : STOP, NULL, &lifetime, false);
	}
	mutex_unlock(&access);
	return ret ? ret : (ssize_t)len;
}
static DEVICE_ATTR_RW(manual_gc);

static ssize_t manu_gc_hold_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(ctrl.hold_ms));
}

static ssize_t manu_gc_hold_store(struct device *dev, struct device_attribute *attr,
				  const char *buf, size_t len)
{
	u32 value;

	if (kstrtouint(buf, 0, &value) || value > GC_HOLD_MAX)
		return -EINVAL;
	mutex_lock(&access);
	WRITE_ONCE(ctrl.hold_ms, value);
	mutex_unlock(&access);
	return len;
}
static DEVICE_ATTR_RW(manu_gc_hold);

static struct attribute *gc_attrs[] = {
	&dev_attr_manual_gc.attr, &dev_attr_manu_gc_hold.attr,
	&dev_attr_manual_gc_status.attr, NULL,
};
static const struct attribute_group direct_group = { .attrs = gc_attrs };
static const struct attribute_group hid_group = { .name = "ufshid", .attrs = gc_attrs };

static int pm_event(struct notifier_block *nb, unsigned long action, void *unused)
{
	int ret = NOTIFY_DONE;

	mutex_lock(&access);
	switch (action) {
	case PM_SUSPEND_PREPARE:
	case PM_HIBERNATION_PREPARE:
	case PM_RESTORE_PREPARE:
		if (ctrl.running)
			query(STOP, NULL, NULL, ctrl.automatic);
		ctrl.suspended = true;
		drop_power();
		ret = NOTIFY_OK;
		break;
	case PM_POST_SUSPEND:
	case PM_POST_HIBERNATION:
	case PM_POST_RESTORE:
		ctrl.suspended = false;
		ret = NOTIFY_OK;
		break;
	}
	mutex_unlock(&access);
	return ret;
}
static struct notifier_block pm_nb = { .notifier_call = pm_event };

static bool exists(struct device *dev, const char *name)
{
	struct kernfs_node *kn = sysfs_get_dirent(dev->kobj.sd, name);

	if (!kn)
		return false;
	sysfs_put(kn);
	return true;
}

static int attach(struct device *dev, struct ufs_hba *hba)
{
	int ret;

	mutex_lock(&binding);
	if (stopping || ctrl.dev || exists(dev, "manual_gc") || exists(dev, "manu_gc_hold") ||
	    exists(dev, "manual_gc_status")) {
		ret = -EBUSY;
		goto out;
	}
	ret = sysfs_create_group(&dev->kobj, &direct_group);
	if (ret)
		goto out;
	ctrl.direct = true;
	/* Some Android images address the HID directory. Never replace
	 * a directory already owned by the controller's UFS feature code.
	 */
	if (!exists(dev, "ufshid"))
		ctrl.hid = !sysfs_create_group(&dev->kobj, &hid_group);
	mutex_lock(&access);
	ctrl.dev = get_device(dev);
	ctrl.hba = hba;
	ctrl.enabled = true;
	WRITE_ONCE(ctrl.hold_ms, 2000);
	mutex_unlock(&access);
out:
	mutex_unlock(&binding);
	return ret;
}

static void detach(struct device *dev)
{
	mutex_lock(&binding);
	if (!ctrl.dev || (dev && ctrl.dev != dev))
		goto out;
	dev = ctrl.dev;
	if (ctrl.hid)
		sysfs_remove_group(&dev->kobj, &hid_group);
	if (ctrl.direct)
		sysfs_remove_group(&dev->kobj, &direct_group);
	mutex_lock(&access);
	if (ctrl.running)
		query(STOP, NULL, NULL, ctrl.automatic);
	drop_power();
	ctrl = (struct controller) { .suspended = ctrl.suspended };
	mutex_unlock(&access);
	cancel_delayed_work_sync(&power_work);
	put_device(dev);
out:
	mutex_unlock(&binding);
}

#ifndef X6833B_GC_TEST
static bool is_board_ufs(struct device *dev)
{
	return dev->of_node && of_device_is_compatible(dev->of_node, "mediatek,mt8183-ufshci") &&
	       of_node_name_eq(dev->of_node, "ufshci") &&
	       !strcmp(dev_name(dev), "11270000.ufshci");
}

static int bind_ufs(struct device *dev)
{
	struct ufs_hba *hba;

	if (!device_is_bound(dev) || strcmp(dev_driver_string(dev), "ufshcd-mtk"))
		return 0;
	hba = dev_get_drvdata(dev);
	if (!hba || hba->dev != dev || !hba->host)
		return -ENODEV;
	return attach(dev, hba);
}

static int scan(struct device *dev, void *data)
{
	if (is_board_ufs(dev)) {
		device_lock(dev);
		bind_ufs(dev);
		device_unlock(dev);
	}
	return 0;
}

static int bus_event(struct notifier_block *nb, unsigned long action, void *ptr)
{
	struct device *dev = ptr;

	if (!is_board_ufs(dev))
		return NOTIFY_DONE;
	if (action == BUS_NOTIFY_BOUND_DRIVER)
		bind_ufs(dev);
	else if (action == BUS_NOTIFY_UNBIND_DRIVER)
		detach(dev);
	return NOTIFY_OK;
}
static struct notifier_block bus_nb = { .notifier_call = bus_event };
#endif

static int __init device_gc_init(void)
{
	int ret;

	BUILD_BUG_ON(offsetof(struct ufs_hba, ufs_device_wlun) != 72);
	BUILD_BUG_ON(offsetof(struct ufs_hba, host_sem) != 576);
	BUILD_BUG_ON(offsetof(struct ufs_hba, dev_info) != 2544);
	BUILD_BUG_ON(offsetof(struct ufs_dev_info, wmanufacturerid) != 4);
	BUILD_BUG_ON(offsetof(struct scsi_device, rev) != 264);
	BUILD_BUG_ON(offsetof(struct scsi_device, sdev_gendev) != 464);
	ret = register_pm_notifier(&pm_nb);
	if (ret)
		return ret;
	service = platform_device_register_data(NULL, X6833B_GC_SERVICE,
						PLATFORM_DEVID_NONE, &ops, sizeof(ops));
	if (IS_ERR(service)) {
		unregister_pm_notifier(&pm_nb);
		return PTR_ERR(service);
	}
#ifdef X6833B_GC_TEST
	ret = ram_attach();
#else
	ret = bus_register_notifier(&platform_bus_type, &bus_nb);
	if (!ret)
		bus_for_each_dev(&platform_bus_type, NULL, NULL, scan);
#endif
	if (ret) {
		platform_device_unregister(service);
		unregister_pm_notifier(&pm_nb);
	}
	return ret;
}
module_init(device_gc_init);

static void __exit device_gc_exit(void)
{
	platform_device_unregister(service);
	unregister_pm_notifier(&pm_nb);
	mutex_lock(&binding);
	stopping = true;
	mutex_unlock(&binding);
	detach(NULL);
#ifdef X6833B_GC_TEST
	root_device_unregister(ram_host);
#else
	bus_unregister_notifier(&platform_bus_type, &bus_nb);
#endif
}
module_exit(device_gc_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("X6833B guarded manual UFS garbage collection");
