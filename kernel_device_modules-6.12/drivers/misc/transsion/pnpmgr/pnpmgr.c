// SPDX-License-Identifier: GPL-2.0-only
/* X6833B PNP service: foreground notifications, thread lists and FPSGO policy. */
#include <linux/cdev.h>
#include <linux/compat.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/module.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "x6833b_performance.h"

#define PNP_THREADS _IOWR('k', 26, int)
#define MAX_TIDS 511
#define FG_DEPTH 512

static dev_t pnp_dev;
static struct cdev pnp_cdev;
static struct class *pnp_class;
static DEFINE_MUTEX(pnp_lock);
static int boost_enable, mwn;
static char activity[128] = "default";
static char usage[256] = "-1";
static char mode[512] = "INVALID";
static char boost[128] = "0";

struct foreground_event {
	int pid;
	int uid;
	int state;
	char name[128];
};

static struct foreground_event events[FG_DEPTH];
static unsigned int head, tail;

enum group_id { ROOT, AMS, BOOST, FSTB, FBT };
static struct pnp_group {
	const char *name;
	enum group_id parent;
	struct kobject *node;
} groups[] = {
	[ROOT] = { "pnpmgr", ROOT },
	[AMS] = { "ams", ROOT },
	[BOOST] = { "fpsgo_boost", ROOT },
	[FSTB] = { "fstb", BOOST },
	[FBT] = { "fbt", BOOST },
};

struct setting {
	struct kobj_attribute attr;
	enum group_id group;
	enum x6833b_key key;
	const char *inactive;
};

static int queue_event(char *line)
{
	struct foreground_event event;
	char *pid = strsep(&line, ",");
	char *uid = strsep(&line, ",");
	char *state = strsep(&line, ",");

	if (!line || !*line || strpbrk(line, " \t\n") ||
	    kstrtoint(pid, 10, &event.pid) || kstrtoint(uid, 10, &event.uid) ||
	    kstrtoint(state, 10, &event.state) || event.pid <= 0 || event.uid <= 0 ||
	    strscpy(event.name, line, sizeof(event.name)) < 0)
		return -EINVAL;
	if (head - tail == FG_DEPTH)
		return -ENOSPC;
	events[head++ % FG_DEPTH] = event;
	return 0;
}

static ssize_t read_control(struct setting *s, char *out)
{
	struct foreground_event *event;

	if (s->inactive && boost_enable < 1)
		return sysfs_emit(out, "%s", s->inactive);
	switch (s->key) {
	case PNP_MWN:
		return sysfs_emit(out, "%d", mwn);
	case PNP_ACTIVITY:
		return sysfs_emit(out, "%s", strlen(activity) < 3 ? "default" : activity);
	case PNP_USAGE:
		return sysfs_emit(out, "%s", usage);
	case PNP_MODE:
		return sysfs_emit(out, "%s", mode);
	case PNP_FOREGROUND:
		return sysfs_emit(out, "-1,-1,-1,default");
	case PNP_FOREGROUND_LIST:
		if (head == tail)
			return sysfs_emit(out, "0,0,0,default");
		event = &events[tail++ % FG_DEPTH];
		return scnprintf(out, 128, "%d,%d,%d,%s", event->pid, event->uid,
				 event->state, event->name);
	case PNP_ENABLE:
		return sysfs_emit(out, "%d", boost_enable);
	case PNP_BOOST:
		return sysfs_emit(out, "%s", boost);
	case PNP_CONF:
	case PNP_NOTIFY:
		return sysfs_emit(out, "disabled\n");
	default:
		if (s->group == FSTB)
			return x6833b_fstb_setting(s->key, NULL, 0, out);
		return x6833b_fbt_setting(s->key, NULL, 0, out);
	}
}

static int write_control(struct setting *s, char *line)
{
	int value;
	size_t len = strlen(line);

	if (s->inactive && boost_enable < 1)
		return 0;
	switch (s->key) {
	case PNP_MWN:
	case PNP_ENABLE:
		if (kstrtoint(line, 10, &value))
			return -EINVAL;
		if (s->key == PNP_ENABLE)
			boost_enable = value;
		else
			mwn = value;
		return 0;
	case PNP_ACTIVITY:
		if (len >= sizeof(activity))
			return -E2BIG;
		return strscpy(activity, line, sizeof(activity));
	case PNP_USAGE:
		if (len >= sizeof(usage))
			return -E2BIG;
		return strscpy(usage, line, sizeof(usage));
	case PNP_MODE:
	case PNP_BOOST:
		if (strpbrk(line, " \t\n"))
			return -EINVAL;
		if (s->key == PNP_MODE)
			return strscpy(mode, line, sizeof(mode));
		if (len >= sizeof(boost))
			return -E2BIG;
		return strscpy(boost, line, sizeof(boost));
	case PNP_FOREGROUND:
		return queue_event(line);
	case PNP_FOREGROUND_LIST:
	case PNP_CONF:
	case PNP_NOTIFY:
		/* Reserved in the stock protocol. */
		return 0;
	default:
		if (s->group == FSTB)
			return x6833b_fstb_setting(s->key, line, len, NULL);
		return x6833b_fbt_setting(s->key, line, len, NULL);
	}
}

static ssize_t pnp_show(struct kobject *kobj, struct kobj_attribute *attr, char *out)
{
	struct setting *s = container_of(attr, struct setting, attr);
	ssize_t ret;

	mutex_lock(&pnp_lock);
	ret = read_control(s, out);
	mutex_unlock(&pnp_lock);
	return ret;
}

static ssize_t pnp_store(struct kobject *kobj, struct kobj_attribute *attr,
			 const char *in, size_t count)
{
	struct setting *s = container_of(attr, struct setting, attr);
	char line[513], *p;
	int ret;

	if (!count || count >= sizeof(line) || memchr(in, '\0', count))
		return -EINVAL;
	memcpy(line, in, count);
	line[count] = '\0';
	p = strim(line);
	if (!*p)
		return -EINVAL;
	mutex_lock(&pnp_lock);
	ret = write_control(s, p);
	mutex_unlock(&pnp_lock);
	if (ret < 0)
		return ret;
	if (s->key <= PNP_BOOST && s->key != PNP_FOREGROUND_LIST)
		sysfs_notify(kobj, NULL, attr->attr.name);
	return count;
}

#define NODE(dir, id, name, off) { __ATTR(name, 0644, pnp_show, pnp_store), dir, PNP_##id, off }
static struct setting settings[] = {
	NODE(ROOT, MWN, mwn, NULL),
	NODE(AMS, ACTIVITY, activity, NULL),
	NODE(AMS, FOREGROUND, foreground, NULL),
	NODE(AMS, FOREGROUND_LIST, foreground_list, NULL),
	NODE(AMS, USAGE, usage, NULL),
	NODE(AMS, MODE, mode_ctl, NULL),
	NODE(BOOST, ENABLE, boost_enable, NULL),
	NODE(BOOST, BOOST, boost_mode, "default_activity,default_mode\n"),
	NODE(BOOST, CONF, usrscn_conf, NULL),
	NODE(BOOST, NOTIFY, usrscn_notify, NULL),
	NODE(FSTB, SOFT, fstb_soft_level, "1 120-10"),
	NODE(FSTB, LIST, fstb_fps_list, "default 0"),
	NODE(FSTB, MARGIN, margin_mode, "-1"),
	NODE(FSTB, DBNC_A, margin_mode_dbnc_a, "-1"),
	NODE(FSTB, DBNC_B, margin_mode_dbnc_b, "-1"),
	NODE(FSTB, ERROR, fstb_tune_error_threshold, "-1"),
	NODE(FSTB, QUANTILE, fstb_tune_quantile, "-1"),
	NODE(FSTB, FIX, fstb_fix_fps, "0"),
	NODE(FSTB, COMM, fstb_fix_fps_comm, "null"),
	NODE(FSTB, SELF, fstb_self_ctrl_fps_enable, "0"),
	NODE(FBT, ADJUST, adjust_loading, "-1"),
	NODE(FBT, LOADING, loading_th, "-1"),
	NODE(FBT, LIGHT, light_loading_policy, "-1"),
	NODE(FBT, BHR, bhr, "-1"),
	NODE(FBT, BHR_OPP, bhr_opp, "-1"),
	NODE(FBT, BOUND, floor_bound, "-1"),
	NODE(FBT, FLOOR, floor_opp, "-1"),
	NODE(FBT, KMIN, kmin, "-1"),
	NODE(FBT, VARIANCE, variance, "-1"),
	NODE(FBT, ULTRA, ultra_rescue, "-1"),
	NODE(FBT, RESCUE, rescue_percent, "-1"),
	NODE(FBT, MIN, min_rescue_percent, "-1"),
	NODE(FBT, SHORT, short_rescue_ns, "-1"),
	NODE(FBT, ENHANCE, rescue_enhance_f, "-1"),
	NODE(FBT, OPP_C, rescue_opp_c, "-1"),
	NODE(FBT, OPP_F, rescue_opp_f, "-1"),
	NODE(FBT, DEQ, deqtime_bound, "-1"),
	NODE(FBT, TIME, dyn_tgt_time_en, "0"),
	NODE(FBT, OFFSET_A, dyn_tgt_time_offset_a, "0"),
	NODE(FBT, OFFSET_B, dyn_tgt_time_offset_b, "0"),
	NODE(FBT, FORECAST, forecast_resuce_en, "0"),
	NODE(FBT, TASKS, forecast_resuce_list, "0"),
	NODE(FBT, COMMAND, fre_db_cmd, "0"),
	NODE(FBT, STATUS, fre_db_status, "0"),
	NODE(FBT, RETARGET, aa_retarget, "0"),
	NODE(FBT, GCC, gcc_enable, "0"),
	NODE(FBT, QR, qr_enable, "0"),
	NODE(FBT, CEILING, enable_ceiling, "0"),
	NODE(FBT, SECOND, rescue_second_enable, "0"),
	NODE(FBT, GROUP, rescue_second_g_enable, "0"),
	NODE(FBT, AFFINITY, boost_affinity, "0"),
	NODE(FBT, GBE1, gbe_enable1, "0"),
	NODE(FBT, GBE2, gbe_enable2, "0"),
};
#undef NODE

/* Despite _IOC_SIZE == 4, the daemon supplies a 512-word array with a
 * TGID in the first word. Only copy back the tids which were found.
 */
static long pnp_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	int __user *user = (int __user *)arg;
	struct task_struct *leader, *thread;
	int tgid, count = 0, *tids;
	long ret = 0;

	if (cmd != PNP_THREADS)
		return -ENOTTY;
	if (get_user(tgid, user))
		return -EFAULT;
	if (tgid <= 0)
		return -EINVAL;
	tids = kmalloc_array(MAX_TIDS, sizeof(*tids), GFP_KERNEL);
	if (!tids)
		return -ENOMEM;
	rcu_read_lock();
	leader = find_task_by_vpid(tgid);
	if (leader && thread_group_leader(leader) && !(leader->flags & PF_KTHREAD)) {
		for_each_thread(leader, thread) {
			int tid = task_pid_vnr(thread);

			if (tid > 0)
				tids[count++] = tid;
			if (count == MAX_TIDS)
				break;
		}
	}
	rcu_read_unlock();
	if (count && copy_to_user(user, tids, count * sizeof(*tids)))
		ret = -EFAULT;
	kfree(tids);
	return ret;
}

static const struct file_operations pnp_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = pnp_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static void remove_controls(void)
{
	int i;

	for (i = ARRAY_SIZE(groups) - 1; i >= 0; i--)
		kobject_put(groups[i].node);
}

static int __init pnp_init(void)
{
	struct device *dev;
	int ret, i;

	for (i = 0; i < ARRAY_SIZE(groups); i++) {
		struct pnp_group *g = &groups[i];

		g->node = kobject_create_and_add(g->name, groups[g->parent].node);
		if (!g->node) {
			ret = -ENOMEM;
			goto drop;
		}
	}
	for (i = 0; i < ARRAY_SIZE(settings); i++) {
		struct setting *s = &settings[i];

		ret = sysfs_create_file(groups[s->group].node, &s->attr.attr);
		if (ret)
			goto drop;
	}
	ret = alloc_chrdev_region(&pnp_dev, 0, 1, "pnpmgr");
	if (ret)
		goto drop;
	pnp_class = class_create("pnpmgr");
	if (IS_ERR(pnp_class)) {
		ret = PTR_ERR(pnp_class);
		goto release;
	}
	cdev_init(&pnp_cdev, &pnp_fops);
	pnp_cdev.owner = THIS_MODULE;
	ret = cdev_add(&pnp_cdev, pnp_dev, 1);
	if (ret)
		goto destroy;
	dev = device_create(pnp_class, NULL, pnp_dev, NULL, "pnpmgr");
	if (!IS_ERR(dev))
		return 0;
	ret = PTR_ERR(dev);
	cdev_del(&pnp_cdev);
destroy:
	class_destroy(pnp_class);
release:
	unregister_chrdev_region(pnp_dev, 1);
drop:
	remove_controls();
	return ret;
}
module_init(pnp_init);

static void __exit pnp_exit(void)
{
	device_destroy(pnp_class, pnp_dev);
	cdev_del(&pnp_cdev);
	class_destroy(pnp_class);
	unregister_chrdev_region(pnp_dev, 1);
	remove_controls();
}
module_exit(pnp_exit);

MODULE_DESCRIPTION("X6833B performance manager and FPSGO controls");
MODULE_LICENSE("GPL");
