// SPDX-License-Identifier: GPL-2.0-only
/* IRQ delivery for the diskless MT6789 audio firmware peer, QEMU virt only. */
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/of_irq.h>
#include "scp.h"

/* Unused tail of a reserved page, outside the virtual device resources. */
#define RV_BASE 0x722ff000
#define RV_CLEAR 0x10c
#define RV_READY 0x110

static struct task_struct *worker;
static void __iomem *box;
static unsigned int irq, replies;
module_param(replies, uint, 0444);

static int raise_irq(unsigned int line)
{
	unsigned long end = jiffies + HZ;
	bool pending = true;
	int ret;

	ret = irq_set_irqchip_state(line, IRQCHIP_STATE_PENDING, true);
	while (!ret && pending) {
		ret = irq_get_irqchip_state(line, IRQCHIP_STATE_PENDING, &pending);
		if (time_after(jiffies, end))
			return -ETIMEDOUT;
		if (pending)
			usleep_range(50, 100);
	}
	synchronize_irq(line);
	return ret;
}

static int rv_thread(void *unused)
{
	while (!kthread_should_stop()) {
		if (readl(box + RV_READY) == 1) {
			if (readl(box + RV_CLEAR) != 1 || raise_irq(irq)) {
				pr_err("VIRT-RV: reply failed\n");
				writel(2, box + RV_READY);
				continue;
			}
			/* The RAM peer must also emulate write-one-to-clear. */
			writel(0, box + RV_CLEAR);
			WRITE_ONCE(replies, replies + 1);
			writel(0, box + RV_READY);
		}
		usleep_range(100, 200);
	}
	return 0;
}

static int __init virt_rv_init(void)
{
	struct device_node *node;
	int line;

	if (!of_property_present(of_root, "x6833b,scp-ram") ||
	    !of_property_present(of_root, "x6833b,rv-ram") ||
	    of_property_match_string(of_root, "model", "linux,dummy-virt") != 0 ||
	    !is_scp_ready(SCP_A_ID) || scp_get_reserve_mem_size(13) != 0x19000 ||
	    scp_get_reserve_mem_size(14) || scp_get_reserve_mem_size(AUDIO_IPI_MEM_ID) != SZ_2M)
		return -ENODEV;
	node = of_find_node_by_path("/scp_audio_mbox@722ff000");
	if (!node)
		return -ENODEV;
	line = of_irq_get(node, 0);
	of_node_put(node);
	if (line <= 0)
		return -ENXIO;
	irq = line;
	box = ioremap(RV_BASE, SZ_4K);
	if (!box)
		return -ENOMEM;
	worker = kthread_run(rv_thread, NULL, "virt-rv");
	if (IS_ERR(worker)) {
		iounmap(box);
		return PTR_ERR(worker);
	}
	return 0;
}

static void __exit virt_rv_exit(void)
{
	kthread_stop(worker);
	iounmap(box);
	pr_info("VIRT-RV: delivered %u replies\n", replies);
}
module_init(virt_rv_init);
module_exit(virt_rv_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("X6833B diskless QEMU audio mailbox IRQ peer");
