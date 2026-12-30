// SPDX-License-Identifier: GPL-2.0-only
/* Remote endpoint for the V908 mailbox tables on QEMU virt. No firmware. */
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/module.h>
#include <linux/of.h>
#include "scp.h"

static unsigned int replies;
module_param(replies, uint, 0444);

static int deliver(unsigned int id, unsigned int index, u32 value)
{
	struct mtk_mbox_pin_recv *pin = scp_ipidev.table[id].pin_recv;
	struct mtk_mbox_info *box = &scp_ipidev.mbdev->info_table[1];
	unsigned int before;
	unsigned long end;
	int ret;

	if (!pin || pin->mbox != 1 || pin->pin_index != index || pin->msg_size != 1 ||
	    pin->offset != index * 2 || !pin->pin_buf || box->irq_num <= 0 ||
	    box->slot != 64 || !box->base || !box->clr_irq_reg)
		return -EINVAL;
	before = READ_ONCE(pin->recv_record.recv_irq_count);
	writel(value, box->base + 4 * pin->offset);
	writel(BIT(index), box->clr_irq_reg);
	ret = irq_set_irqchip_state(box->irq_num, IRQCHIP_STATE_PENDING, true);
	end = jiffies + HZ;
	while (!ret && READ_ONCE(pin->recv_record.recv_irq_count) == before) {
		if (time_after(jiffies, end))
			ret = -ETIMEDOUT;
		usleep_range(50, 100);
	}
	synchronize_irq(box->irq_num);
	/* RAM has no write-one-to-clear behavior. */
	writel(0, box->clr_irq_reg);
	return ret;
}

static int __init virt_scp_init(void)
{
	static const unsigned int targets[] = { 250, 330, 400 };
	struct mtk_mbox_pin_send *send;
	struct mtk_mbox_info *box;
	unsigned int i;
	int ret;

	if (!of_machine_is_compatible("linux,dummy-virt") ||
	    !of_property_read_bool(of_root, "x6833b,scp-ram") ||
	    !scp_ipidev.ipi_inited || scp_ipidev.mbdev->count != 4 ||
	    is_scp_ready(SCP_A_ID))
		return -ENODEV;
	if (scp_get_reserve_mem_phys(SCP_A_SECDUMP_MEM_ID) != 0x73000000 ||
	    scp_get_reserve_mem_size(SCP_A_SECDUMP_MEM_ID) != SZ_2M ||
	    scp_get_reserve_mem_size(SENS_MEM_ID) != SZ_1M ||
	    scp_get_reserve_mem_size(AUDIO_IPI_MEM_ID) != SZ_2M ||
	    scp_get_reserve_mem_size(13) != 0x19000 || scp_get_reserve_mem_size(14))
		return -EINVAL;
	box = &scp_ipidev.mbdev->info_table[1];
	send = scp_ipidev.table[IPI_OUT_C_SLEEP_0].pin_send;
	if (!send || send->mbox != 1 || send->pin_index != 2 || send->offset != 4 ||
	    send->msg_size != 2 || !box->set_irq_reg)
		return -EINVAL;
	ret = deliver(IPI_IN_SCP_READY_0, 15, 0xc0000);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(targets); i++) {
		unsigned long end = jiffies + HZ;
		u32 cmd, param;

		while (!(readl(box->set_irq_reg) & BIT(2))) {
			if (time_after(jiffies, end))
				return -ETIMEDOUT;
			usleep_range(50, 100);
		}
		cmd = readl(box->base + 16);
		param = readl(box->base + 20);
		if (cmd != 7 || param != (targets[i] | (64 << 16)))
			return -EPROTO;
		writel(0, box->set_irq_reg);
		ret = deliver(IPI_OUT_C_SLEEP_0, 21, 0);
		if (ret)
			return ret;
		replies++;
	}
	for (i = 0; i < 100 && !is_scp_ready(SCP_A_ID); i++)
		usleep_range(1000, 2000);
	if (!is_scp_ready(SCP_A_ID))
		return -ETIMEDOUT;
	pr_notice("VIRT-SCP: ready, 3 calibration replies via mailbox IRQ\n");
	return 0;
}

static void __exit virt_scp_exit(void)
{
}
module_init(virt_scp_init);
module_exit(virt_scp_exit);
MODULE_LICENSE("GPL");
