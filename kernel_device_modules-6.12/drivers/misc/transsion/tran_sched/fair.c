// SPDX-License-Identifier: GPL-2.0-only
/* X6833B stock fair.ko contract, reimplemented against public 6.12 APIs.
 * Stock SHA256: 179956ccf01f8d02cd3b752eb4339b43a99dc0960ba297e84ba1c4a9527e1af3.
 * Do not place this isolated candidate in a phone load list without its gates.
 */
#include <linux/capability.h>
#include <linux/cpu.h>
#include <linux/cred.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pid.h>
#include <linux/proc_fs.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/user_namespace.h>
#include <trace/hooks/sched.h>
#include <uapi/linux/sched/types.h>
#include "tran_sched.h"
#include "tran_sched_parse.h"

struct tran_sched_key key_task_list[TRAN_SCHED_KEYS];
int global_scene, global_uid;
EXPORT_SYMBOL(key_task_list);
EXPORT_SYMBOL(global_scene);
EXPORT_SYMBOL(global_uid);

static DEFINE_SPINLOCK(state_lock);
static DEFINE_MUTEX(control_lock);
static struct pid *key_pids[TRAN_SCHED_KEYS];
/* launcher UI/render and SurfaceFlinger/RenderEngine, respectively. */
static struct pid *roles[TRAN_SCHED_KEYS];
static struct proc_dir_entry *sched_dir;

struct tran_sched_lease {
	struct task_struct *task;
	struct sched_attr saved;
	cpumask_var_t allowed;
	int cpu;
	bool policy_changed, affinity_changed;
};

static struct tran_sched_lease *leases[TRAN_SCHED_KEYS];

static bool launcher_comm(const char *comm)
{
	return !strcmp(comm, "ion.XOSLauncher") || !strcmp(comm, "sion.hilauncher") ||
	       !strcmp(comm, "auncher.upgrade");
}

static void replace_roles(unsigned int index, struct task_struct *leader,
			  struct task_struct *render)
{
	struct pid *old_leader, *old_render;
	unsigned long flags;

	spin_lock_irqsave(&state_lock, flags);
	old_leader = roles[index];
	old_render = roles[index + 1];
	roles[index] = get_pid(task_pid(leader));
	roles[index + 1] = get_pid(task_pid(render));
	spin_unlock_irqrestore(&state_lock, flags);
	put_pid(old_leader);
	put_pid(old_render);
}

/* try_to_wake_up holds pi_lock with interrupts disabled. task_lock() in
 * get_task_comm() is unsafe here. Take only a hint and check both names
 * again in the sleepable scene writer before changing a scheduling policy.
 */
static void wake_comm(char *comm, struct task_struct *p)
{
	unsigned int i;

	for (i = 0; i < TASK_COMM_LEN - 1; i++) {
		comm[i] = READ_ONCE(p->comm[i]);
		if (!comm[i])
			break;
	}
	comm[i] = '\0';
}

void tran_animation_key_task(struct task_struct *p)
{
	struct task_struct *leader;
	char comm[TASK_COMM_LEN], group[TASK_COMM_LEN];

	if (!p || p->flags & PF_KTHREAD)
		return;
	wake_comm(comm, p);
	if (strcmp(comm, "RenderThread") && strcmp(comm, "RenderEngine"))
		return;
	/* Thread-group identity, not an unlocked legacy children/sibling walk.
	 * Discover each render thread when it actually wakes; retain references
	 * instead of reusing bare numeric PIDs after task exit.
	 */
	rcu_read_lock();
	leader = READ_ONCE(p->group_leader);
	wake_comm(group, leader);
	if (!strcmp(comm, "RenderThread") && launcher_comm(group))
		replace_roles(0, leader, p);
	else if (!strcmp(comm, "RenderEngine") && !strcmp(group, "surfaceflinger"))
		replace_roles(2, leader, p);
	rcu_read_unlock();
}
EXPORT_SYMBOL(tran_animation_key_task);

int is_animation_scene(void)
{
	return (unsigned int)READ_ONCE(global_scene) - 2U < 5U;
}
EXPORT_SYMBOL(is_animation_scene);

int is_animation_key_task(struct task_struct *p)
{
	unsigned long flags;
	unsigned int i;
	int found = 0;

	if (!p)
		return 0;
	spin_lock_irqsave(&state_lock, flags);
	for (i = 0; i < ARRAY_SIZE(roles); i++)
		if (roles[i] && roles[i] == task_pid(p)) {
			found = 1;
			break;
		}
	spin_unlock_irqrestore(&state_lock, flags);
	return found;
}
EXPORT_SYMBOL(is_animation_key_task);

int is_cold_launch_key_task(struct task_struct *p)
{
	struct pid *old = NULL;
	unsigned long flags;
	unsigned int uid, i;
	char comm[TASK_COMM_LEN];
	int found = 0;

	if (!p)
		return 0;
	rcu_read_lock();
	uid = __kuid_val(task_uid(p));
	rcu_read_unlock();
	get_task_comm(comm, p);
	spin_lock_irqsave(&state_lock, flags);
	if (READ_ONCE(global_scene) != 1 || uid != (unsigned int)READ_ONCE(global_uid))
		goto out;
	for (i = 0; i < ARRAY_SIZE(key_task_list); i++) {
		if (key_pids[i] && key_pids[i] == task_pid(p)) {
			found = 1;
			break;
		}
		if (key_task_list[i].comm[0] &&
		    !strncmp(key_task_list[i].comm, comm, TRAN_SCHED_COMM)) {
			old = key_pids[i];
			key_pids[i] = get_pid(task_pid(p));
			WRITE_ONCE(key_task_list[i].pid, task_pid_nr(p));
			found = 1;
			break;
		}
	}
out:
	spin_unlock_irqrestore(&state_lock, flags);
	put_pid(old);
	return found;
}
EXPORT_SYMBOL(is_cold_launch_key_task);

int select_key_tasks_ux_cpu(struct task_struct *p)
{
	unsigned long flags;
	unsigned int i;
	char comm[TASK_COMM_LEN];
	int cpu = -1;

	if (!p)
		return -1;
	get_task_comm(comm, p);
	spin_lock_irqsave(&state_lock, flags);
	for (i = 0; i < ARRAY_SIZE(key_task_list); i++) {
		if (key_task_list[i].comm[0] &&
		    !strncmp(key_task_list[i].comm, comm, TRAN_SCHED_COMM)) {
			cpu = 7 - i;
			break;
		}
	}
	spin_unlock_irqrestore(&state_lock, flags);
	/* Stock checked only online state. Never return a CPU outside affinity,
	 * possible topology or the active mask to the 6.12 scheduler.
	 */
	if (cpu < 0 || cpu >= nr_cpu_ids || !cpu_active(cpu) ||
	    !cpumask_test_cpu(cpu, p->cpus_ptr))
		return -1;
	return cpu;
}
EXPORT_SYMBOL(select_key_tasks_ux_cpu);

void tran_select_task_rq_fair(void *unused, struct task_struct *p, int prev_cpu,
			      int sd_flag, int wake_flags, int *new_cpu)
{
	if (new_cpu && is_cold_launch_key_task(p))
		*new_cpu = select_key_tasks_ux_cpu(p);
}
EXPORT_SYMBOL(tran_select_task_rq_fair);

static void lease_free(struct tran_sched_lease *lease)
{
	free_cpumask_var(lease->allowed);
	put_task_struct(lease->task);
	kfree(lease);
}

static int lease_restore(struct tran_sched_lease *lease)
{
	struct task_struct *p = lease->task;
	unsigned long flags;
	bool owned;
	int ret, first = 0;

	if (!pid_alive(p)) {
		lease->policy_changed = lease->affinity_changed = false;
		return 0;
	}
	if (lease->affinity_changed) {
		raw_spin_lock_irqsave(&p->pi_lock, flags);
		owned = cpumask_equal(&p->cpus_mask, cpumask_of(lease->cpu));
		raw_spin_unlock_irqrestore(&p->pi_lock, flags);
		/* Do not overwrite a subsequent cpuset/administrator decision. */
		ret = owned ? set_cpus_allowed_ptr(p, lease->allowed) : 0;
		if (ret)
			first = ret;
		else
			lease->affinity_changed = false;
	}
	if (lease->policy_changed) {
		raw_spin_lock_irqsave(&p->pi_lock, flags);
		owned = p->policy == SCHED_FIFO && p->rt_priority == 1;
		raw_spin_unlock_irqrestore(&p->pi_lock, flags);
		ret = owned ? sched_setattr_nocheck(p, &lease->saved) : 0;
		if (ret && !first)
			first = ret;
		if (!ret)
			lease->policy_changed = false;
	}
	return first;
}

/* control_lock serializes every sleepable scheduling transaction. */
static int restore_leases(void)
{
	unsigned int i;
	int ret, first = 0;

	for (i = 0; i < ARRAY_SIZE(leases); i++) {
		if (!leases[i])
			continue;
		ret = lease_restore(leases[i]);
		if (ret && !first)
			first = ret;
		if (!leases[i]->policy_changed && !leases[i]->affinity_changed) {
			lease_free(leases[i]);
			leases[i] = NULL;
		}
	}
	return first;
}

static bool valid_pair(struct task_struct *leader, struct task_struct *render,
		       bool launcher)
{
	char group[TASK_COMM_LEN], comm[TASK_COMM_LEN];

	if (!leader || !render || !pid_alive(leader) || !pid_alive(render) ||
	    READ_ONCE(render->group_leader) != leader)
		return false;
	get_task_comm(group, leader);
	get_task_comm(comm, render);
	if (launcher)
		return launcher_comm(group) && !strcmp(comm, "RenderThread");
	return !strcmp(group, "surfaceflinger") && !strcmp(comm, "RenderEngine");
}

static int apply_leases(void)
{
	struct task_struct *tasks[TRAN_SCHED_KEYS] = { 0 };
	struct sched_param fifo = { .sched_priority = 1 };
	unsigned long flags;
	unsigned int i;
	int ret = restore_leases();

	if (ret)
		return ret;
	spin_lock_irqsave(&state_lock, flags);
	for (i = 0; i < ARRAY_SIZE(tasks); i++)
		tasks[i] = get_pid_task(roles[i], PIDTYPE_PID);
	spin_unlock_irqrestore(&state_lock, flags);
	for (i = 0; i < ARRAY_SIZE(tasks); i += 2) {
		if (valid_pair(tasks[i], tasks[i + 1], !i))
			continue;
		if (tasks[i])
			put_task_struct(tasks[i]);
		if (tasks[i + 1])
			put_task_struct(tasks[i + 1]);
		tasks[i] = tasks[i + 1] = NULL;
	}
	cpus_read_lock();
	for (i = 0; i < ARRAY_SIZE(tasks); i++) {
		struct task_struct *p = tasks[i];
		struct tran_sched_lease *lease;
		int cpu = i < 2 ? 7 : 6;

		if (!p)
			continue;
		if (!pid_alive(p) || p->flags & PF_KTHREAD)
			continue;
		lease = kzalloc(sizeof(*lease), GFP_KERNEL);
		if (!lease) {
			ret = -ENOMEM;
			break;
		}
		if (!alloc_cpumask_var(&lease->allowed, GFP_KERNEL)) {
			kfree(lease);
			ret = -ENOMEM;
			break;
		}
		get_task_struct(p);
		lease->task = p;
		lease->cpu = cpu;
		lease->saved.size = sizeof(lease->saved);
		raw_spin_lock_irqsave(&p->pi_lock, flags);
		cpumask_copy(lease->allowed, &p->cpus_mask);
		lease->saved.sched_policy = p->policy;
		lease->saved.sched_nice = task_nice(p);
		lease->saved.sched_priority = p->rt_priority;
		lease->saved.sched_flags = p->sched_reset_on_fork ? SCHED_FLAG_RESET_ON_FORK : 0;
		raw_spin_unlock_irqrestore(&p->pi_lock, flags);
		leases[i] = lease;
		/* Never demote an existing RT/deadline policy to a guessed value. */
		if (i < 2 && (lease->saved.sched_policy == SCHED_NORMAL ||
			      lease->saved.sched_policy == SCHED_BATCH)) {
			ret = sched_setscheduler_nocheck(p, SCHED_FIFO, &fifo);
			if (ret)
				break;
			lease->policy_changed = true;
		}
		if (cpu < nr_cpu_ids && cpu_active(cpu) &&
		    cpumask_test_cpu(cpu, lease->allowed)) {
			ret = set_cpus_allowed_ptr(p, cpumask_of(cpu));
			if (ret)
				break;
			lease->affinity_changed = true;
		}
	}
	cpus_read_unlock();
	for (i = 0; i < ARRAY_SIZE(tasks); i++)
		if (tasks[i])
			put_task_struct(tasks[i]);
	if (ret)
		/* Failed restoration remains owned and is retried on the next write. */
		restore_leases();
	return ret;
}

static void clear_pids_locked(void)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(key_pids); i++) {
		put_pid(key_pids[i]);
		key_pids[i] = NULL;
		WRITE_ONCE(key_task_list[i].pid, 0);
	}
}

static ssize_t number_read(struct file *file, char __user *buf, size_t count, loff_t *pos)
{
	bool scene = (unsigned long)pde_data(file_inode(file));
	char text[32];
	int value = scene ? READ_ONCE(global_scene) : READ_ONCE(global_uid);
	int len = scnprintf(text, sizeof(text), scene ? "scene=%d\n" : "uid=%d\n", value);

	return simple_read_from_buffer(buf, count, pos, text, len);
}

static ssize_t number_write(struct file *file, const char __user *buf, size_t count, loff_t *pos)
{
	bool scene = (unsigned long)pde_data(file_inode(file));
	unsigned long flags;
	char text[31];
	int value, ret;

	if (!ns_capable(&init_user_ns, CAP_SYS_NICE))
		return -EPERM;
	if (count > sizeof(text))
		return -E2BIG;
	if (copy_from_user(text, buf, count))
		return -EFAULT;
	ret = tran_sched_parse_number(text, count, &value);
	if (ret)
		return ret;
	if (!scene && value < 0)
		return -ERANGE;
	mutex_lock(&control_lock);
	if (!scene || !value)
		ret = restore_leases();
	else if (value == 2 || value == 3 || value == 6)
		ret = apply_leases();
	if (!ret) {
		spin_lock_irqsave(&state_lock, flags);
		if (scene) {
			WRITE_ONCE(global_scene, value);
			if (!value) {
				WRITE_ONCE(global_uid, 0);
				clear_pids_locked();
				memset(key_task_list, 0, sizeof(key_task_list));
			}
		} else {
			WRITE_ONCE(global_uid, value);
			clear_pids_locked();
		}
		spin_unlock_irqrestore(&state_lock, flags);
	}
	mutex_unlock(&control_lock);
	return ret ? ret : count;
}

static ssize_t keys_read(struct file *file, char __user *buf, size_t count, loff_t *pos)
{
	unsigned long flags;
	unsigned int i;
	char text[69];
	int len = 0;

	spin_lock_irqsave(&state_lock, flags);
	for (i = 0; i < ARRAY_SIZE(key_task_list); i++)
		if (key_task_list[i].comm[0])
			len += scnprintf(text + len, sizeof(text) - len, " %.*s\n",
					 TRAN_SCHED_COMM - 1, key_task_list[i].comm);
	spin_unlock_irqrestore(&state_lock, flags);
	return simple_read_from_buffer(buf, count, pos, text, len);
}

static ssize_t keys_write(struct file *file, const char __user *buf, size_t count, loff_t *pos)
{
	struct tran_sched_key draft[TRAN_SCHED_KEYS];
	unsigned long flags;
	char text[67];
	int ret;

	if (!ns_capable(&init_user_ns, CAP_SYS_NICE))
		return -EPERM;
	if (count > sizeof(text))
		return -E2BIG;
	if (copy_from_user(text, buf, count))
		return -EFAULT;
	ret = tran_sched_parse_keys(text, count, draft);
	if (ret)
		return ret;
	mutex_lock(&control_lock);
	spin_lock_irqsave(&state_lock, flags);
	clear_pids_locked();
	memcpy(key_task_list, draft, sizeof(draft));
	spin_unlock_irqrestore(&state_lock, flags);
	mutex_unlock(&control_lock);
	return count;
}

static const struct proc_ops number_ops = {
	.proc_read = number_read,
	.proc_write = number_write,
	.proc_lseek = default_llseek,
};

static const struct proc_ops keys_ops = {
	.proc_read = keys_read,
	.proc_write = keys_write,
	.proc_lseek = default_llseek,
};

static void wakeup_probe(void *unused, struct task_struct *p)
{
	tran_animation_key_task(p);
}

static int __init tran_sched_init(void)
{
	int ret;

	BUILD_BUG_ON(sizeof(key_task_list) != 80);
	sched_dir = proc_mkdir("tran_sched", NULL);
	if (!sched_dir)
		return -ENOMEM;
	if (!proc_create_data("scene", 0666, sched_dir, &number_ops, (void *)1UL) ||
	    !proc_create_data("uid", 0666, sched_dir, &number_ops, NULL) ||
	    !proc_create("key_tasks", 0666, sched_dir, &keys_ops)) {
		ret = -ENOMEM;
		goto failed;
	}
	/* Exactly the stock registration: the try-to-wake-up discovery hook.
	 * Register LAST: restricted hooks have no unregister API. Nothing after
	 * successful publication can fail, and this module deliberately has no
	 * module_exit (ordinary unloading is refused by the kernel).
	 */
	ret = register_trace_android_rvh_try_to_wake_up(wakeup_probe, NULL);
	if (!ret)
		return 0;
failed:
	proc_remove(sched_dir);
	sched_dir = NULL;
	return ret;
}

module_init(tran_sched_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("X6833B stock scene/key-task scheduler contract for 6.12");
