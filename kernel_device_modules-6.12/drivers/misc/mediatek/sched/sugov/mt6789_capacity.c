// SPDX-License-Identifier: GPL-2.0-only
/* MT6789 CPUHVFS legacy capacity table for the two X6833B CPU clusters. */
#include <linux/arch_topology.h>
#include <linux/cpu.h>
#include <linux/energy_model.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/sched/topology.h>
#include <linux/slab.h>
#include <sched/sched.h>

#include "cpufreq.h"
#include "mt6789_capacity.h"

#define MT6789_DOMAINS 2

struct capacity_update {
	struct device *dev;
	struct em_perf_table *old;
	struct em_perf_table *next;
	bool applied;
};

static struct capacity_update updates[MT6789_DOMAINS];
static struct pd_capacity_info domains[MT6789_DOMAINS];
static unsigned long saved_scale[MAX_NR_CPUS];

/* The GKI exports em_dev_update_perf_domain(), but not em_table_free(). */
static void release_table(struct kref *ref)
{
	struct em_perf_table *table = container_of(ref, struct em_perf_table, kref);

	kfree_rcu(table, rcu);
}

void mt6789_release_capacity(bool rollback)
{
	int i, cpu;

	for (i = 0; i < MT6789_DOMAINS; i++) {
		struct capacity_update *update = &updates[i];
		struct pd_capacity_info *info = &domains[i];

		if (rollback && update->applied) {
			if (em_dev_update_perf_domain(update->dev, update->old))
				pr_err("MT6789: could not restore EM domain %d\n", i);
			for_each_cpu(cpu, &info->cpus)
				per_cpu(cpu_scale, cpu) = saved_scale[cpu];
		}
		if (update->next)
			kref_put(&update->next->kref, release_table);
		if (update->old)
			kref_put(&update->old->kref, release_table);
		*update = (struct capacity_update){};
		if (!rollback)
			continue;
		kfree(info->caps);
		kfree(info->util_opp);
		kfree(info->util_freq);
		*info = (struct pd_capacity_info){};
	}
}

static int prepare_domain(int id, struct em_perf_domain *pd, void __iomem *base,
			  unsigned int *offset, u32 cost_mode)
{
	struct capacity_update *update = &updates[id];
	struct pd_capacity_info *info = &domains[id];
	struct em_perf_table *old, *next;
	int i, j, nr = pd->nr_perf_states;
	unsigned long cap, max_freq, power;

	/* Each descending table ends with one more copy of the last entry. */
	if (*offset >= CAPACITY_TBL_SIZE || nr < 2 ||
	    nr >= (CAPACITY_TBL_SIZE - *offset) / CAPACITY_ENTRY_SIZE)
		return -EINVAL;
	info->nr_caps = nr;
	cpumask_copy(&info->cpus, em_span_cpus(pd));
	update->dev = get_cpu_device(cpumask_first(&info->cpus));
	if (!update->dev || update->dev->em_pd != pd)
		return -ENODEV;
	info->caps = kcalloc(nr, sizeof(*info->caps), GFP_KERNEL);
	if (!info->caps)
		return -ENOMEM;
	for (i = 0; i < nr; i++) {
		cap = ioread16(base + *offset);
		if (!cap || cap > SCHED_CAPACITY_SCALE || (i && cap > info->caps[i - 1]))
			return -EINVAL;
		info->caps[i] = cap;
		*offset += CAPACITY_ENTRY_SIZE;
	}
	if (ioread16(base + *offset) != info->caps[nr - 1])
		return -EINVAL;
	*offset += CAPACITY_ENTRY_SIZE;
	info->util_opp = kcalloc(info->caps[0] + 1, sizeof(*info->util_opp), GFP_KERNEL);
	info->util_freq = kcalloc(info->caps[0] + 1, sizeof(*info->util_freq), GFP_KERNEL);
	if (!info->util_opp || !info->util_freq)
		return -ENOMEM;

	/*
	 * Build privately; neither a bad second cluster nor a short table may
	 * change the live EM. Save a reference for later init failure unwind.
	 */
	next = kzalloc(struct_size(next, state, nr), GFP_KERNEL);
	if (!next)
		return -ENOMEM;
	kref_init(&next->kref);
	update->next = next;
	rcu_read_lock();
	old = rcu_dereference(pd->em_table);
	if (old && kref_get_unless_zero(&old->kref))
		update->old = old;
	rcu_read_unlock();
	if (!update->old)
		return -EAGAIN;
	memcpy(next->state, old->state, flex_array_size(next, state, nr));
	max_freq = next->state[nr - 1].frequency;
	for (i = 0; i < nr; i++) {
		struct em_perf_state *state = &next->state[nr - i - 1];
		int lower = i + 1 < nr ? (int)info->caps[i + 1] : -1;

		if (!state->frequency || state->frequency > INT_MAX || !state->power ||
		    (i && state->frequency >= next->state[nr - i].frequency) ||
		    check_mul_overflow(state->power, 10UL, &power))
			return -EINVAL;
		state->performance = info->caps[i];
		if (cost_mode == 1)
			state->cost = mul_u64_u64_div_u64(max_freq, power, state->frequency);
		else if (cost_mode == 2)
			state->cost = state->power;
		else
			state->cost = power / state->performance;
		for (j = info->caps[i]; j > lower; j--) {
			info->util_opp[j] = i;
			info->util_freq[j] = state->frequency;
		}
	}
	return 0;
}

static int read_capacity(void __iomem *base, u32 cost_mode)
{
	unsigned int offset = 0;
	int count = 0, cpu, ret;

	if (nr_cpu_ids != 8 || num_possible_cpus() != 8)
		return -EINVAL;
	for_each_possible_cpu(cpu) {
		struct em_perf_domain *pd = em_cpu_get(cpu);
		int cluster = cpu >= 6;

		if (cpu >= MAX_NR_CPUS || !pd)
			return -ENODEV;
		if (topology_cluster_id(cpu) != cluster ||
		    !cpumask_test_cpu(cpu, em_span_cpus(pd)) ||
		    cpumask_first(em_span_cpus(pd)) != (cluster ? 6 : 0))
			return -EINVAL;
		if (cpu != cpumask_first(em_span_cpus(pd)))
			continue;
		if (count >= MT6789_DOMAINS)
			return -EINVAL;
		ret = prepare_domain(count, pd, base, &offset, cost_mode);
		if (ret)
			return ret;
		count++;
	}
	if (count != MT6789_DOMAINS || cpumask_weight(&domains[0].cpus) != 6 ||
	    cpumask_weight(&domains[1].cpus) != 2 ||
	    cpumask_intersects(&domains[0].cpus, &domains[1].cpus) ||
	    !cpumask_subset(&domains[0].cpus, cpu_possible_mask) ||
	    !cpumask_subset(&domains[1].cpus, cpu_possible_mask))
		return -EINVAL;
	return 0;
}

int mt6789_prepare_capacity(struct pd_capacity_info **table, int *count,
			    const struct resource *csram)
{
	struct device_node *node = of_find_node_by_name(NULL, "eas-info");
	u32 addr, offset, thermal, cost_mode = 0;
	void __iomem *base;
	int cpu, i, ret = -EINVAL;

	if (!node)
		return -ENODEV;
	if (!csram || !of_device_is_available(node) ||
	    !of_device_is_compatible(node, "mediatek,eas-info") ||
	    of_property_read_u32(node, "csram-base", &addr) ||
	    of_property_read_u32(node, "offs-cap", &offset) ||
	    of_property_read_u32(node, "offs-thermal-limit", &thermal) ||
	    offset != CAPACITY_TBL_OFFSET || thermal < offset + CAPACITY_TBL_SIZE ||
	    csram->start != addr || (u64)thermal + sizeof(u32) > resource_size(csram) ||
	    !IS_ALIGNED(thermal, sizeof(u32)) || !IS_ALIGNED(addr, sizeof(u32)) ||
	    addr > U32_MAX - thermal)
		goto put;
	if (of_find_property(node, "freq-based-cost", NULL) &&
	    (of_property_read_u32(node, "freq-based-cost", &cost_mode) || cost_mode > 2))
		goto put;
	base = ioremap(addr + offset, CAPACITY_TBL_SIZE);
	if (!base) {
		ret = -EIO;
		goto put;
	}
	ret = read_capacity(base, cost_mode);
	iounmap(base);
	if (ret)
		goto put;
	for (i = 0; i < MT6789_DOMAINS; i++) {
		struct capacity_update *update = &updates[i];
		struct pd_capacity_info *info = &domains[i];

		ret = em_dev_update_perf_domain(update->dev, update->next);
		if (ret)
			goto put;
		update->applied = true;
		for_each_cpu(cpu, &info->cpus) {
			saved_scale[cpu] = per_cpu(cpu_scale, cpu);
			if (saved_scale[cpu] == info->caps[0])
				pr_info("capacity match: cpu=%d, cpu_scale=%lu, pd_info_cap=%lu\n",
					cpu, saved_scale[cpu], info->caps[0]);
			else
				per_cpu(cpu_scale, cpu) = info->caps[0];
		}
	}
	*table = domains;
	*count = MT6789_DOMAINS;
put:
	of_node_put(node);
	return ret;
}
