// SPDX-License-Identifier: GPL-2.0-only
/* Diskless Linux virt only. Model the trim curve, not a measured oscillator. */
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include "clk-fmeter.h"

static void __iomem *osc;
static unsigned int samples;
module_param(samples, uint, 0444);

static unsigned int frequency(unsigned int id, enum FMETER_TYPE type)
{
	u32 config = readl(osc + 0x2c0);
	unsigned int nominal;

	if (id != 36 || type != ABIST || readl(osc + 0x2c4) != 10496 ||
	    readl(osc + 0x2c8) != 65)
		return 0;
	switch (config & ~0x7fU) {
	case 0x38a900:
		nominal = 250;
		break;
	case 0x52a900:
		nominal = 330;
		break;
	case 0x5ea900:
		nominal = 400;
		break;
	default:
		return 0;
	}
	samples++;
	return 1000 * (nominal + (config & 0x7f) - 64);
}

static const struct fmeter_ops ops = { .get_fmeter_freq = frequency };

static int __init virt_fmeter_init(void)
{
	if (!of_machine_is_compatible("linux,dummy-virt") ||
	    !of_property_read_bool(of_root, "x6833b,scp-ram"))
		return -ENODEV;
	osc = ioremap(0x700f0000, SZ_4K);
	if (!osc)
		return -ENOMEM;
	/* clk-common has no refcounted ops removal, keep the supplier resident. */
	fmeter_set_ops(&ops);
	return 0;
}
module_init(virt_fmeter_init);
MODULE_LICENSE("GPL");
