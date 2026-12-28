// SPDX-License-Identifier: GPL-2.0-only
/* X6833B aggregate CPU monitor. Keep process identities out of the kernel log. */
#include <linux/module.h>
#include <linux/workqueue.h>
#include "tran_cpu.h"

static int kmonitor_delay = 10000;
static struct tran_time previous[NR_CPUS];
static void monitor(struct work_struct *work);
static DECLARE_DELAYED_WORK(monitor_work, monitor);

static int set_delay(const char *value, const struct kernel_param *kp)
{
	int ms, ret = kstrtoint(value, 0, &ms);

	if (ret)
		return ret;
	if (ms < 1000 || ms > 3600000)
		return -ERANGE;
	WRITE_ONCE(*(int *)kp->arg, ms);
	return 0;
}

static const struct kernel_param_ops delay_ops = {
	.set = set_delay,
	.get = param_get_int,
};
module_param_cb(kmonitor_delay, &delay_ops, &kmonitor_delay, 0664);
MODULE_PARM_DESC(kmonitor_delay, "Sampling interval in ms (1000..3600000)");

static void monitor(struct work_struct *work)
{
	struct tran_time delta;
	u8 usage[NR_CPUS];
	u64 *ns = delta.ns, total;
	char line[NR_CPUS * 7 + 1];
	int cpu, len = 0;

	tran_sample(previous, &delta, usage);
	total = tran_total(&delta);
	for_each_possible_cpu(cpu)
		len += scnprintf(line + len, sizeof(line) - len, " [%2u]", usage[cpu]);
	pr_info("[K] Cpus Usage%s\n", line);
	pr_info("[K] user[%02llu],system[%02llu],iowait[%02llu],irq[%02llu],idle[%02llu]\n",
		tran_pct(ns[USER] + ns[NICE], total), tran_pct(ns[SYSTEM], total),
		tran_pct(ns[IOWAIT], total), tran_pct(ns[IRQ_TIME] + ns[SOFTIRQ_TIME], total),
		tran_pct(ns[IDLE], total));
	queue_delayed_work(system_freezable_power_efficient_wq, &monitor_work,
			   msecs_to_jiffies(READ_ONCE(kmonitor_delay)));
}

static int __init perf_monitor_init(void)
{
	int cpu;

	for_each_possible_cpu(cpu)
		tran_read_cpu(cpu, &previous[cpu]);
	queue_delayed_work(system_freezable_power_efficient_wq, &monitor_work,
			   msecs_to_jiffies(kmonitor_delay));
	return 0;
}

static void __exit perf_monitor_exit(void)
{
	cancel_delayed_work_sync(&monitor_work);
}

module_init(perf_monitor_init);
module_exit(perf_monitor_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Transsion X6833B aggregate CPU statistics");
