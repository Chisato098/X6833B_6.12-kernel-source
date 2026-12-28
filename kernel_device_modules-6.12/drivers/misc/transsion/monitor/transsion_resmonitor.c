// SPDX-License-Identifier: GPL-2.0-only
/* X6833B V908 resource_monitor proc ABI on 6.12. */
#include <linux/cred.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/sched/cputime.h>
#include <linux/sched/signal.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include "tran_cpu.h"

#define TOP 20
#define HISTORY 4096

static int profile_second = 6, ignore_cpu_count, find_pid_adj, count = 10;
module_param(profile_second, int, 0644);
module_param(ignore_cpu_count, int, 0644);
module_param(find_pid_adj, int, 0644);
module_param(count, int, 0644);

static struct proc_dir_entry *parent;
static struct tran_time prev[NR_CPUS];
static DEFINE_MUTEX(sample_lock);

struct row {
	pid_t pid;
	uid_t uid;
	int adj;
	char name[TASK_COMM_LEN];
	u64 time;
	unsigned long rss, vm, shared;
};

struct sample {
	struct tran_time delta;
	u8 load[NR_CPUS];
	struct row cpu[TOP], mem[TOP];
};

/* A collision discards one delta. Never index an array by a userspace PID. */
struct history {
	pid_t pid;
	u64 start, time;
	unsigned long generation;
};

static struct history *history;
static unsigned long generation;
static struct sample latest, next_sample;

static void insert(struct row *rows, const struct row *r, bool memory)
{
	u64 val = memory ? r->rss : r->time;
	int i;

	for (i = 0; i < TOP; i++) {
		if (val <= (memory ? rows[i].rss : rows[i].time))
			continue;
		memmove(rows + i + 1, rows + i, (TOP - i - 1) * sizeof(*r));
		rows[i] = *r;
		break;
	}
}

static void collect_tasks(struct sample *s)
{
	struct task_struct *p;
	unsigned int scanned = 0;

	generation++;
	rcu_read_lock();
	for_each_process(p) {
		struct row r = {};
		struct history *h;
		struct mm_struct *mm;
		u64 utime, stime, total;

		if (++scanned > HISTORY)
			break;
		r.pid = task_pid_nr(p);
		if (r.pid <= 0 || (p->flags & PF_KTHREAD))
			continue;
		h = &history[r.pid % HISTORY];
		thread_group_cputime_adjusted(p, &utime, &stime);
		total = utime + stime;
		if (h->pid == r.pid && h->start == p->start_boottime &&
		    h->generation + 1 == generation && total > h->time)
			r.time = total - h->time;
		*h = (struct history){ r.pid, p->start_boottime, total, generation };
		r.uid = __kuid_val(task_uid(p));
		r.adj = READ_ONCE(p->signal->oom_score_adj);
		get_task_comm(r.name, p);
		strreplace(r.name, '\n', '_');
		task_lock(p);
		mm = p->mm;
		if (mm) {
			r.rss = get_mm_rss(mm);
			r.vm = READ_ONCE(mm->total_vm);
			r.shared = get_mm_counter(mm, MM_FILEPAGES) +
				   get_mm_counter(mm, MM_SHMEMPAGES);
		}
		task_unlock(p);
		insert(s->cpu, &r, false);
		insert(s->mem, &r, true);
	}
	rcu_read_unlock();
}

static void monitor(struct work_struct *work);
static DECLARE_DELAYED_WORK(sample_work, monitor);

static void monitor(struct work_struct *work)
{
	unsigned int sec = clamp(READ_ONCE(profile_second), 1, 3600);

	memset(&next_sample, 0, sizeof(next_sample));
	tran_sample(prev, &next_sample.delta, next_sample.load);
	collect_tasks(&next_sample);
	mutex_lock(&sample_lock);
	latest = next_sample;
	mutex_unlock(&sample_lock);
	queue_delayed_work(system_freezable_power_efficient_wq, &sample_work, sec * HZ);
}

static void show_time(struct seq_file *m, const struct tran_time *t)
{
	int i;

	for (i = 0; i < N_FIELDS; i++)
		seq_printf(m, " %llu", t->ns[i]);
	seq_putc(m, '\n');
}

static int core_time(struct seq_file *m, void *v)
{
	struct tran_time sum = {}, now;
	int i, cpu;

	for_each_possible_cpu(cpu) {
		tran_read_cpu(cpu, &now);
		for (i = 0; i < N_FIELDS; i++)
			sum.ns[i] += now.ns[i];
	}
	seq_puts(m, "cpu");
	show_time(m, &sum);
	for_each_online_cpu(cpu) {
		tran_read_cpu(cpu, &now);
		seq_printf(m, "cpu%d", cpu);
		show_time(m, &now);
	}
	return 0;
}

static int cpu_info_lite(struct seq_file *m, void *v)
{
	struct tran_time t;
	u64 total;

	mutex_lock(&sample_lock);
	t = latest.delta;
	mutex_unlock(&sample_lock);
	total = tran_total(&t);
	seq_printf(m, "Usr: %llu%%, Sys: %llu%%, IO: %llu%%, IRQ: %llu%%\n",
		   tran_pct(t.ns[USER] + t.ns[NICE], total), tran_pct(t.ns[SYSTEM], total),
		   tran_pct(t.ns[IOWAIT], total), tran_pct(t.ns[IRQ_TIME] + t.ns[SOFTIRQ_TIME], total));
	return 0;
}

static int cpu_info(struct seq_file *m, void *v)
{
	int i, cpu, limit = clamp(READ_ONCE(count), 1, TOP);
	int skip = clamp(READ_ONCE(ignore_cpu_count), 0, NR_CPUS);
	u64 total;

	mutex_lock(&sample_lock);
	total = tran_total(&latest.delta);
	seq_puts(m, "CPU usage per core: ");
	for_each_possible_cpu(cpu)
		if (cpu >= skip)
			seq_printf(m, "[%u] ", latest.load[cpu]);
	seq_puts(m, "\nPID UID Name CPU Time CPU Usage\n");
	for (i = 0; i < limit && latest.cpu[i].pid; i++) {
		const struct row *r = &latest.cpu[i];

		seq_printf(m, "%d %u %16s %llu %llu%%\n", r->pid, r->uid, r->name,
			   r->time, tran_pct(r->time, total));
	}
	mutex_unlock(&sample_lock);
	return 0;
}

static int mem_info(struct seq_file *m, void *v)
{
	int i, limit = clamp(READ_ONCE(count), 1, TOP);

	seq_puts(m, "PID UID ADJ Name Resident Total_Vm Shared\n");
	mutex_lock(&sample_lock);
	for (i = 0; i < limit && latest.mem[i].pid; i++) {
		const struct row *r = &latest.mem[i];

		seq_printf(m, "%d %u %d %16s %lu %lu %lu\n", r->pid, r->uid, r->adj,
			   r->name, r->rss, r->vm, r->shared);
	}
	mutex_unlock(&sample_lock);
	return 0;
}

static int pid_adj(struct seq_file *m, void *v)
{
	struct task_struct *p;
	int pid = READ_ONCE(find_pid_adj), adj = 1000;

	rcu_read_lock();
	p = pid > 0 ? find_task_by_vpid(pid) : NULL;
	if (p)
		adj = READ_ONCE(p->signal->oom_score_adj);
	rcu_read_unlock();
	seq_printf(m, "%d\n", adj);
	return 0;
}

static int batt_id(struct seq_file *m, void *v)
{
	/* V908 show_batteryID always reports the default profile index. */
	seq_puts(m, "Battery ID=0\n");
	return 0;
}

static int __init resmonitor_init(void)
{
	int cpu;

	history = kvcalloc(HISTORY, sizeof(*history), GFP_KERNEL);
	if (!history)
		return -ENOMEM;
	parent = proc_mkdir("resource_monitor", NULL);
	/* Restrict the per-process reports to privileged readers. */
	if (!parent || !proc_create_single("core_time", 0444, parent, core_time) ||
	    !proc_create_single("cpu_info_lite", 0444, parent, cpu_info_lite) ||
	    !proc_create_single("cpu_info", 0400, parent, cpu_info) ||
	    !proc_create_single("mem_info", 0400, parent, mem_info) ||
	    !proc_create_single("pid_adj", 0400, parent, pid_adj) ||
	    !proc_create_single("batt_id", 0444, parent, batt_id)) {
		proc_remove(parent);
		kvfree(history);
		return -ENOMEM;
	}
	for_each_possible_cpu(cpu)
		tran_read_cpu(cpu, &prev[cpu]);
	queue_delayed_work(system_freezable_power_efficient_wq, &sample_work, 0);
	return 0;
}

static void __exit resmonitor_exit(void)
{
	cancel_delayed_work_sync(&sample_work);
	proc_remove(parent);
	kvfree(history);
}

module_init(resmonitor_init);
module_exit(resmonitor_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Transsion X6833B CPU and memory resource monitor");
