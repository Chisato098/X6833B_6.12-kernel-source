// SPDX-License-Identifier: GPL-2.0-only
/* Test both boundaries of the legacy 128-byte TX half on QEMU virt. */
#include <linux/module.h>
#include <linux/of.h>
#include <linux/soc/mediatek/mtk-mbox.h>
#include "scp_audio_ipi.h"

static int __init virt_mailbox_init(void)
{
	u8 data[256] __aligned(8);

	if (!of_property_present(of_root, "x6833b,scp-ram") ||
	    !of_property_present(of_root, "x6833b,mailbox-ram") ||
	    of_property_match_string(of_root, "model", "linux,dummy-virt") != 0 ||
	    !is_audio_mbox_init_done())
		return -ENODEV;
	for (int i = 0; i < ARRAY_SIZE(data); i++)
		data[i] = i ^ 0xa5;
	/* These must fail before the controller touches the IRQ or acquires SCP. */
	if (scp_send_message(SCP_AUDIO_IPI_TEST1, data, 113, 1, 0) != MBOX_PLT_ERR ||
	    scp_send_message(SCP_AUDIO_IPI_TEST1, data, 240, 1, 0) != MBOX_PLT_ERR ||
	    scp_send_message(SCP_AUDIO_IPI_TEST1, data, 241, 1, 0) >= 0 ||
	    scp_send_message(SCP_AUDIO_NR_IPI, data, 4, 1, 0) >= 0 ||
	    scp_send_message(SCP_AUDIO_IPI_TEST1, NULL, 4, 1, 0) >= 0)
		return -EPROTO;
	if (scp_send_message(SCP_AUDIO_IPI_TEST1, data, 112, 1, 0) != MBOX_DONE)
		return -EIO;
	pr_notice("VIRT-MBOX: accepted 112, rejected 113/240/241, channel and NULL\n");
	return 0;
}

static void __exit virt_mailbox_exit(void)
{
}
module_init(virt_mailbox_init);
module_exit(virt_mailbox_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("X6833B QEMU audio mailbox payload boundaries");
