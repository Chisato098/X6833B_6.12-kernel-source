// SPDX-License-Identifier: GPL-2.0-only
/* X6833B UX tags. Leave EEVDF selection and MTK's restricted hooks alone. */
#include <linux/capability.h>
#include <linux/compat.h>
#include <linux/hashtable.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/pid.h>
#include <linux/proc_fs.h>
#include <linux/sched/task.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <trace/events/sched.h>
#include <trace/hooks/sched.h>
#include "trans_sched_abi.h"

struct ux_record {
	struct hlist_node link;
	/* Key only. The final free_task hook removes it before reuse. */
	struct task_struct *key;
	u64 burst, cumulative;
	u32 tag;
};

static DEFINE_HASHTABLE(records, 7);
static DEFINE_RAW_SPINLOCK(ux_lock);
static unsigned int nr_records, enabled, scene, debug;
static u64 requests, expired;
static struct proc_dir_entry *directory;

static struct ux_record *lookup(struct task_struct *task)
{
	struct ux_record *rec;

	hash_for_each_possible(records, rec, link, (unsigned long)task)
		if (rec->key == task)
			return rec;
	return NULL;
}

static void task_free(void *unused, struct task_struct *task)
{
	struct ux_record *rec;
	unsigned long flags;

	if (!READ_ONCE(nr_records))
		return;
	raw_spin_lock_irqsave(&ux_lock, flags);
	rec = lookup(task);
	if (rec) {
		hash_del(&rec->link);
		WRITE_ONCE(nr_records, nr_records - 1);
	}
	raw_spin_unlock_irqrestore(&ux_lock, flags);
	kfree(rec);
}

static void account(void *unused, struct task_struct *task, u64 delta)
{
	struct ux_record *rec;
	unsigned long flags;

	if (!READ_ONCE(enabled) || !READ_ONCE(nr_records))
		return;
	raw_spin_lock_irqsave(&ux_lock, flags);
	rec = lookup(task);
	if (rec && enabled) {
		u32 budget = trans_budget_ns(rec->tag, scene);

		if (rec->burst < budget && delta >= budget - rec->burst)
			expired++;
		rec->burst += delta;
		rec->cumulative = READ_ONCE(task->se.sum_exec_runtime);
	}
	raw_spin_unlock_irqrestore(&ux_lock, flags);
}

/* The actual runnable transition is a fresh burst. Only request a local
 * scheduling decision. No direct runqueue access or changes to cpusets,
 * fair queues, task policy, or the VIP driver's per-task data.
 */
static void wakeup(void *unused, struct task_struct *task)
{
	struct ux_record *next, *prev;
	unsigned long flags;
	u32 active = 0;
	bool request = false;

	if (!READ_ONCE(enabled) || !READ_ONCE(nr_records))
		return;
	raw_spin_lock_irqsave(&ux_lock, flags);
	next = lookup(task);
	if (!next || !enabled)
		goto out;
	next->burst = 0;
	if (task == current || task_cpu(task) != raw_smp_processor_id() ||
	    READ_ONCE(task->policy) != SCHED_NORMAL || current->policy != SCHED_NORMAL ||
	    READ_ONCE(task->prio) < MAX_RT_PRIO || current->prio < MAX_RT_PRIO ||
	    (current->flags & (PF_KTHREAD | PF_IDLE)) || (task->flags & PF_KTHREAD))
		goto out;
	prev = lookup(current);
	if (prev && prev->burst < trans_budget_ns(prev->tag, scene))
		active = prev->tag;
	if (next->tag > active && !test_tsk_need_resched(current)) {
		request = true;
		requests++;
	}
out:
	raw_spin_unlock_irqrestore(&ux_lock, flags);
	if (request) {
		set_tsk_need_resched(current);
		set_preempt_need_resched();
	}
}

static int change_tag(struct task_struct *task, u32 tag)
{
	struct ux_record *rec, *new;
	unsigned long flags;
	int ret = 0;

	if (!tag) {
		task_free(NULL, task);
		return 0;
	}
	if (task->flags & (PF_KTHREAD | PF_EXITING))
		return -EINVAL;
	new = kzalloc(sizeof(*new), GFP_KERNEL);
	if (!new)
		return -ENOMEM;
	raw_spin_lock_irqsave(&ux_lock, flags);
	rec = lookup(task);
	if (!enabled) {
		ret = -EAGAIN;
	} else if (rec) {
		rec->tag = tag;
	} else if (nr_records >= 512) {
		ret = -ENOSPC;
	} else {
		new->key = task;
		new->tag = tag;
		new->cumulative = READ_ONCE(task->se.sum_exec_runtime);
		hash_add(records, &new->link, (unsigned long)task);
		WRITE_ONCE(nr_records, nr_records + 1);
		new = NULL;
	}
	raw_spin_unlock_irqrestore(&ux_lock, flags);
	kfree(new);
	return ret;
}

static struct task_struct *lookup_tid(int tid)
{
	struct pid *pid = find_get_pid(tid);
	struct task_struct *task = get_pid_task(pid, PIDTYPE_PID);

	put_pid(pid);
	return task;
}

static long tags(struct trans_ux __user *ptr, bool write)
{
	struct task_struct *task;
	struct trans_ux ux;
	struct ux_record *rec;
	unsigned long flags;
	char label[64];
	int ret;

	if (copy_from_user(&ux, ptr, sizeof(ux)))
		return -EFAULT;
	if (ux.tid < 1 || ux.tid > 32768 || (write && ux.tag && !trans_budget_ns(ux.tag, 0)))
		return -EINVAL;
	if (write && ux.label && copy_from_user(label, u64_to_user_ptr(ux.label), sizeof(label)))
		return -EFAULT;
	task = lookup_tid(ux.tid);
	if (!task)
		return write ? -ESRCH : put_user(0, &ptr->tag);
	if (write) {
		ret = change_tag(task, ux.tag);
		if (!ret && READ_ONCE(debug) == 1)
			pr_info_ratelimited("trans_sched tag %#x tid %d\n", ux.tag, ux.tid);
	} else {
		raw_spin_lock_irqsave(&ux_lock, flags);
		rec = lookup(task);
		ux.tag = rec ? rec->tag : 0;
		raw_spin_unlock_irqrestore(&ux_lock, flags);
		ret = put_user(ux.tag, &ptr->tag);
	}
	put_task_struct(task);
	return ret;
}

static long report_task(void __user *arg)
{
	struct trans_report info;
	struct task_struct *task;
	struct ux_record *rec;
	char text[256] = {}, comm[TASK_COMM_LEN];
	u64 sum = 0, burst = 0;
	unsigned long flags;
	u32 tag = 0;

	if (copy_from_user(&info, arg, sizeof(info)))
		return -EFAULT;
	if (info.tid < 1 || info.tid > 32768 || !info.buffer)
		return -EINVAL;
	task = lookup_tid(info.tid);
	if (task) {
		get_task_comm(comm, task);
		raw_spin_lock_irqsave(&ux_lock, flags);
		rec = lookup(task);
		if (rec) {
			tag = rec->tag;
			burst = rec->burst;
			sum = rec->cumulative;
		}
		raw_spin_unlock_irqrestore(&ux_lock, flags);
		scnprintf(text, sizeof(text),
			  "comm=%s pid=%d tgid=%d total_run=%llu sum_exec_runtime=%llu ux_tags=%#x magic=%#x,%#x",
			  comm, info.tid, task_tgid_vnr(task), burst, sum, tag,
			  tag ? 0x43484544 : 0, tag ? 0x535f545f : 0);
		put_task_struct(task);
	}
	return copy_to_user(u64_to_user_ptr(info.buffer), text,
			    min_t(size_t, info.length, sizeof(text))) ? -EFAULT : 0;
}

static int control(unsigned int *setting, unsigned int value)
{
	unsigned long flags;

	if (value > (setting == &enabled ? 1 : 2))
		return -EINVAL;
	raw_spin_lock_irqsave(&ux_lock, flags);
	WRITE_ONCE(*setting, value);
	raw_spin_unlock_irqrestore(&ux_lock, flags);
	return 0;
}

static long trans_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	void __user *p = (void __user *)arg;
	u32 val;

	if (cmd == TRANS_READ_ENABLE)
		return put_user(READ_ONCE(enabled), (u32 __user *)p);
	if (!capable(CAP_SYS_NICE))
		return -EPERM;
	if (cmd == TRANS_WRITE_ENABLE) {
		if (get_user(val, (u32 __user *)p))
			return -EFAULT;
		return control(&enabled, val);
	}
	if (!READ_ONCE(enabled))
		return 0;
	switch (cmd) {
	case TRANS_WRITE_SCENE:
		if (get_user(val, (u32 __user *)p))
			return -EFAULT;
		return control(&scene, val);
	case TRANS_READ_SCENE:
		return put_user(READ_ONCE(scene), (u32 __user *)p);
	case TRANS_WRITE_UX:
	case TRANS_READ_UX:
		return tags(p, cmd == TRANS_WRITE_UX);
	case TRANS_REPORT:
		return report_task(p);
	case TRANS_DUMP:
		pr_info_ratelimited("trans_sched records=%u requests=%llu expired=%llu\n",
				    READ_ONCE(nr_records), READ_ONCE(requests), READ_ONCE(expired));
		return 0;
	default:
		return -ENOTTY;
	}
}

static const struct file_operations fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = trans_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static struct miscdevice dev = {
	.name = "trans_sched", .minor = MISC_DYNAMIC_MINOR, .fops = &fops,
};

static ssize_t read_control(struct file *file, char __user *buf, size_t size, loff_t *pos)
{
	unsigned int *setting = pde_data(file_inode(file));
	char text[24];
	int len;

	len = scnprintf(text, sizeof(text), "%s=%u\n", setting == &enabled ? "enable" : "debug mode",
			READ_ONCE(*setting));
	return simple_read_from_buffer(buf, size, pos, text, len);
}

static ssize_t write_control(struct file *file, const char __user *buf, size_t size, loff_t *pos)
{
	char text[16];
	u32 val;
	int ret;

	if (!capable(CAP_SYS_NICE))
		return -EPERM;
	if (!size || size >= sizeof(text))
		return -EINVAL;
	if (copy_from_user(text, buf, size))
		return -EFAULT;
	text[size] = '\0';
	if (memchr(text, '\0', size) || kstrtou32(strim(text), 10, &val))
		return -EINVAL;
	ret = control(pde_data(file_inode(file)), val);
	if (ret)
		return ret;
	return size;
}

static const struct proc_ops proc_ops = {
	.proc_read = read_control,
	.proc_write = write_control,
	.proc_lseek = default_llseek,
};

static int show_stats(struct seq_file *s, void *v)
{
	seq_printf(s, "records=%u requests=%llu expired=%llu\n", READ_ONCE(nr_records),
		   READ_ONCE(requests), READ_ONCE(expired));
	return 0;
}

static int __init trans_init(void)
{
	int ret;

	ret = register_trace_android_vh_free_task(task_free, NULL);
	if (ret)
		return ret;
	ret = register_trace_sched_stat_runtime(account, NULL);
	if (ret)
		goto free_hook;
	ret = register_trace_sched_wakeup(wakeup, NULL);
	if (ret)
		goto runtime_hook;
	ret = -ENOMEM;
	directory = proc_mkdir("trans_scheduler", NULL);
	if (!directory)
		goto wake_hook;
	if (!proc_create_data("enable", 0644, directory, &proc_ops, &enabled) ||
	    !proc_create_data("debug", 0644, directory, &proc_ops, &debug) ||
	    !proc_create_single("stats", 0400, directory, show_stats))
		goto proc;
	ret = misc_register(&dev);
	if (!ret)
		return 0;
proc:
	proc_remove(directory);
wake_hook:
	unregister_trace_sched_wakeup(wakeup, NULL);
runtime_hook:
	unregister_trace_sched_stat_runtime(account, NULL);
free_hook:
	unregister_trace_android_vh_free_task(task_free, NULL);
	tracepoint_synchronize_unregister();
	return ret;
}

static void __exit trans_exit(void)
{
	struct ux_record *rec;
	struct hlist_node *tmp;
	unsigned int i;

	misc_deregister(&dev);
	proc_remove(directory);
	unregister_trace_sched_wakeup(wakeup, NULL);
	unregister_trace_sched_stat_runtime(account, NULL);
	unregister_trace_android_vh_free_task(task_free, NULL);
	tracepoint_synchronize_unregister();
	hash_for_each_safe(records, i, tmp, rec, link) {
		hash_del(&rec->link);
		kfree(rec);
	}
}

module_init(trans_init);
module_exit(trans_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("X6833B UX thread tags and bounded fair wakeup hints");
