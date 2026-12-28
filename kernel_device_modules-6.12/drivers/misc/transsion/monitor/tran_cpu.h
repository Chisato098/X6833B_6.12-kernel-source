/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_TRAN_CPU_H
#define _X6833B_TRAN_CPU_H

#include <linux/kernel_stat.h>
#include <linux/math64.h>
#include <linux/tick.h>

/* Keep the ten V908 core_time columns in nanoseconds, including NO_HZ idle. */
enum tran_field { USER, NICE, SYSTEM, IDLE, IOWAIT, IRQ_TIME, SOFTIRQ_TIME,
		  STEAL, GUEST, GUEST_NICE, N_FIELDS };

struct tran_time {
	u64 ns[N_FIELDS];
};

static inline void tran_read_cpu(int cpu, struct tran_time *t)
{
	static const u8 index[] = {
		CPUTIME_USER, CPUTIME_NICE, CPUTIME_SYSTEM, CPUTIME_IDLE,
		CPUTIME_IOWAIT, CPUTIME_IRQ, CPUTIME_SOFTIRQ, CPUTIME_STEAL,
		CPUTIME_GUEST, CPUTIME_GUEST_NICE,
	};
	struct kernel_cpustat stat;
	u64 us;
	int i;

	kcpustat_cpu_fetch(&stat, cpu);
	for (i = 0; i < N_FIELDS; i++)
		t->ns[i] = stat.cpustat[index[i]];
	if (!cpu_online(cpu))
		return;
	us = get_cpu_idle_time_us(cpu, NULL);
	if (us != U64_MAX)
		t->ns[IDLE] = us * NSEC_PER_USEC;
	us = get_cpu_iowait_time_us(cpu, NULL);
	if (us != U64_MAX)
		t->ns[IOWAIT] = us * NSEC_PER_USEC;
}

static inline u64 tran_total(const struct tran_time *t)
{
	u64 total = 0;
	int i;

	/* Guest time is already included in user/nice. */
	for (i = 0; i < GUEST; i++)
		total += t->ns[i];
	return total;
}

static inline u64 tran_pct(u64 part, u64 total)
{
	return total ? mul_u64_u64_div_u64(min(part, total), 100, total) : 0;
}

/* Each module owns its history. A counter can regress during CPU hotplug. */
static inline void tran_sample(struct tran_time *prev, struct tran_time *sum,
			       u8 *usage)
{
	struct tran_time now, delta;
	int cpu, i;
	u64 total;

	memset(sum, 0, sizeof(*sum));
	for_each_possible_cpu(cpu) {
		tran_read_cpu(cpu, &now);
		for (i = 0; i < N_FIELDS; i++) {
			u64 old = prev[cpu].ns[i];

			delta.ns[i] = now.ns[i] > old ? now.ns[i] - old : 0;
			sum->ns[i] += delta.ns[i];
		}
		prev[cpu] = now;
		total = tran_total(&delta);
		usage[cpu] = tran_pct(total - delta.ns[IDLE] - delta.ns[IOWAIT], total);
	}
}
#endif
