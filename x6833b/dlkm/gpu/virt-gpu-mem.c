// SPDX-License-Identifier: GPL-2.0-only
/* Read the public SSPM API after probing the production module on QEMU. */
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <mtk_qos_bound.h>
#include <sspm_reservedmem_define.h>

static bool valid;
module_param(valid, bool, 0444);

/* Re-read through the provider after kbase and its delayed work have run. */
static int checked(char *out, const struct kernel_param *kp)
{
	void __iomem *buf = (void __iomem *)(uintptr_t)sspm_reserve_mem_get_virt(GPU_MEM_ID);

	if (!valid || !buf || readl(buf) != 1 || readl(buf + 4092) || readl(buf + 4096) != 0x8d)
		return -EINVAL;
	return sysfs_emit(out, "ok\n");
}

static const struct kernel_param_ops gpu_check = { .get = checked };
module_param_cb(record, &gpu_check, NULL, 0444);

static int __init verify_mem(void)
{
	static const u32 sizes[] = { 0x100100, 0, 0, 0x1800, 0x1000, 0x2000,
				     0x9000, 0x1000, 0 };
	phys_addr_t base;
	u32 i, offset = 0;
	void __iomem *buf;

	if (!of_machine_is_compatible("linux,dummy-virt") ||
	    !of_property_read_bool(of_root, "x6833b,sspm-ram"))
		return -ENODEV;
	BUILD_BUG_ON(ARRAY_SIZE(sizes) != NUMS_MEM_ID);
	base = sspm_reserve_mem_get_virt(SSPM_MEM_ID);
	if (!!base != valid || !!sspm_sbuf_get(0x20000) != valid)
		return -EINVAL;
	for (i = 0; i < ARRAY_SIZE(sizes); i++) {
		if (sspm_reserve_mem_get_size(i) != sizes[i] ||
		    sspm_reserve_mem_get_phys(i) != (valid ? 0x71070000 + offset : 0) ||
		    sspm_reserve_mem_get_virt(i) != (valid ? base + offset : 0))
			return -EINVAL;
		offset += sizes[i];
	}
	if (!valid)
		return 0;
	buf = (void __iomem *)(uintptr_t)sspm_sbuf_get(0x207e8);
	if (!buf)
		return -EINVAL;
	writel(QOS_BOUND_VER_TAG, buf);
	buf = (void __iomem *)(uintptr_t)base;
	if (readl(buf) != PLT_INIT || readl(buf + 8) != sizes[0] ||
	    readl(buf + sizes[0] - 4) != PLT_INIT || readl(buf + 0x10d900))
		return -EINVAL;
	/* Sentinels in the first and last words of the GPU record. */
	writel(0x42, buf + 0x10d900);
	writel(0x77, buf + 0x10e8fc);
	writel(0x8d, buf + 0x10e900);
	return 0;
}
module_init(verify_mem);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("X6833B QEMU-only SSPM shared-memory check");
