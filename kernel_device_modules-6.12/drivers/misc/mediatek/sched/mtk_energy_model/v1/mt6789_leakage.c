// SPDX-License-Identifier: GPL-2.0-only
/* MT6789 X6833B CPU leakage coefficients in the CPUHVFS USRAM window. */
#include <linux/bitfield.h>
#include <linux/energy_model.h>
#include <linux/export.h>
#include <linux/io.h>
#include <linux/mutex.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/rcupdate.h>
#include <linux/slab.h>

#include "energy_model.h"

#define LKG_CPUS	8
#define LKG_CLUSTERS	2
#define LKG_OPPS	36
#define LKG_OFFSET	0x240
#define LKG_SIZE	(LKG_CLUSTERS * LKG_OPPS * sizeof(u64))

struct mt6789_lkg {
	void __iomem *base;
	u64 coeff[LKG_CLUSTERS][LKG_OPPS];
};

static DEFINE_MUTEX(lkg_lock);
static struct mt6789_lkg __rcu *lkg;

static u64 read_coeff(struct mt6789_lkg *data, unsigned int cluster, unsigned int opp)
{
	u64 *slot = &data->coeff[cluster][opp];
	u64 value = READ_ONCE(*slot);
	void __iomem *addr;

	if (!value) {
		/* Firmware supplies two 32-bit words. Retry an empty slot later. */
		addr = data->base + (cluster * LKG_OPPS + opp) * sizeof(u64);
		value = readl_relaxed(addr);
		value |= (u64)readl_relaxed(addr + sizeof(u32)) << 32;
		if (value)
			return cmpxchg_relaxed(slot, 0, value) ?: value;
	}
	return value;
}

unsigned int mtk_get_leakage(unsigned int cpu, unsigned int opp, unsigned int temperature)
{
	struct mt6789_lkg *data;
	s64 a, b, c, power;
	u64 coeff;

	if (cpu >= LKG_CPUS || opp >= LKG_OPPS || temperature > 150)
		return 0;
	rcu_read_lock();
	data = rcu_dereference(lkg);
	coeff = data ? read_coeff(data, cpu >= 6, opp) : 0;
	rcu_read_unlock();

	a = FIELD_GET(GENMASK_ULL(11, 0), coeff);
	b = FIELD_GET(GENMASK_ULL(31, 12), coeff);
	c = upper_32_bits(coeff);
	/* Both V908 domains report tenths of a power unit. */
	power = temperature * (temperature * a - b) + c;
	return power > 0 ? power / 10 : 0;
}
EXPORT_SYMBOL_GPL(mtk_get_leakage);

static int check_domains(void)
{
	int cpu;

	if (nr_cpu_ids != LKG_CPUS || num_possible_cpus() != LKG_CPUS)
		return -EINVAL;
	for_each_possible_cpu(cpu) {
		struct em_perf_domain *pd = em_cpu_get(cpu);

		/* The EM span also includes the temporarily offline CPUs. */
		if (!pd)
			return -EPROBE_DEFER;
		if (cpumask_weight(em_span_cpus(pd)) != (cpu < 6 ? 6 : 2) ||
		    cpumask_first(em_span_cpus(pd)) != (cpu < 6 ? 0 : 6) ||
		    !cpumask_test_cpu(cpu, em_span_cpus(pd)))
			return -EINVAL;
	}
	return 0;
}

static int mt6789_lkg_probe(struct platform_device *pdev)
{
	struct device_node *node;
	struct mt6789_lkg *data;
	struct resource *res, usram;
	int ret;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res || !IS_ALIGNED(res->start, sizeof(u32)) ||
	    resource_size(res) < LKG_OFFSET + LKG_SIZE)
		return -EINVAL;
	node = of_find_compatible_node(NULL, NULL, "mediatek,cpufreq-hybrid");
	if (!node)
		return -ENODEV;
	ret = of_device_is_available(node) ? of_address_to_resource(node, 0, &usram) : -ENODEV;
	of_node_put(node);
	if (ret)
		return ret;
	if (usram.start != res->start || usram.end != res->end)
		return -EINVAL;
	ret = check_domains();
	if (ret)
		return ret;

	guard(mutex)(&lkg_lock);
	if (rcu_access_pointer(lkg))
		return -EBUSY;
	data = devm_kzalloc(&pdev->dev, sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;
	/* Shared with CPUFreq. Only map the two coefficient blocks for reading. */
	data->base = devm_ioremap(&pdev->dev, res->start + LKG_OFFSET, LKG_SIZE);
	if (!data->base)
		return -ENOMEM;
	rcu_assign_pointer(lkg, data);
	return 0;
}

static void mt6789_lkg_remove(struct platform_device *pdev)
{
	guard(mutex)(&lkg_lock);
	RCU_INIT_POINTER(lkg, NULL);
	/* Finish all reads before the device-managed mapping is released. */
	synchronize_rcu();
}

static const struct of_device_id mt6789_lkg_match[] = {
	{ .compatible = "mediatek,mtk-lkg" },
	{}
};

static struct platform_driver mt6789_lkg_driver = {
	.probe = mt6789_lkg_probe,
	.remove = mt6789_lkg_remove,
	.driver = {
		.name = "mtk-lkg",
		.of_match_table = mt6789_lkg_match,
	},
};

int mtk_static_power_init(void)
{
	return platform_driver_register(&mt6789_lkg_driver);
}

void mtk_static_power_exit(void)
{
	platform_driver_unregister(&mt6789_lkg_driver);
}
