// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2020 MediaTek Inc.
 */

#include <linux/of.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/debugfs.h>
#include <linux/interrupt.h>
#include <linux/miscdevice.h>
#include <linux/soc/mediatek/mtk-mbox.h>
#include "scp_audio_fs.h"
#include "audio_mbox.h"

#if IS_ENABLED(CONFIG_MTK_TINYSYS_SCP_SUPPORT)
#include "scp_ipi_pin.h"
#endif

static u32 audio_mbox_pin_buf[AUDIO_MBOX_RECV_SLOT_SIZE];
static bool init_done;
static DEFINE_MUTEX(audio_tx_lock);
static DEFINE_MUTEX(audio_probe_lock);
static struct dentry *audio_debug;
static unsigned long wake_enabled;

struct mtk_mbox_info audio_mbox_table[AUDIO_TOTAL_MBOX] = {
	{ .opt = MBOX_OPT_QUEUE_DIR, .is64d = true},
	{ .opt = MBOX_OPT_QUEUE_DIR, .is64d = true}
};

static struct mtk_mbox_pin_send audio_mbox_pin_send[AUDIO_TOTAL_SEND_PIN] = {
	{
		.mbox = AUDIO_MBOX0_CH_ID,
		.offset = AUDIO_MBOX_SEND_SLOT_OFFSET,
		.msg_size = AUDIO_MBOX_SEND_SLOT_SIZE,
		.pin_index = 0,
	},
};

static struct mtk_mbox_pin_recv audio_mbox_pin_recv[AUDIO_TOTAL_RECV_PIN] = {
	{
		.mbox = AUDIO_MBOX1_CH_ID,
		.offset = AUDIO_MBOX_RECV_SLOT_OFFSET,
		.msg_size = AUDIO_MBOX_RECV_SLOT_SIZE,
		.pin_index = 0,
		.mbox_pin_cb = audio_mbox_pin_cb,
		.pin_buf = audio_mbox_pin_buf,
	},
};

struct mtk_mbox_device audio_mboxdev = {
	.name = "audio_mailbox",
	.pin_recv_table = audio_mbox_pin_recv,
	.pin_send_table = audio_mbox_pin_send,
	.info_table = audio_mbox_table,
	.count = AUDIO_TOTAL_MBOX,
	.recv_count = AUDIO_TOTAL_RECV_PIN,
	.send_count = AUDIO_TOTAL_SEND_PIN,
	.post_cb = scp_clr_spm_reg,
};


bool is_audio_mbox_init_done(void)
{
	return READ_ONCE(init_done);
}
EXPORT_SYMBOL_GPL(is_audio_mbox_init_done);

int audio_mbox_send(void *msg, unsigned int wait)
{
	int ret;
	struct mtk_mbox_device *mbdev = &audio_mboxdev;
	struct mtk_mbox_pin_send *pin_send = &audio_mbox_pin_send[0];
	ktime_t ts;

	if (!mutex_trylock(&audio_tx_lock))
		return MBOX_PIN_BUSY;
	if (!init_done || !msg || ((struct mtk_ipi_msg *)msg)->ipihd.len >
	    pin_send->msg_size * MBOX_SLOT_SIZE - sizeof(struct mtk_ipi_msg_hd)) {
		mutex_unlock(&audio_tx_lock);
		return MBOX_PLT_ERR;
	}

	/* TODO : maybe move to audio_ipi_queue */
	if (scp_awake_lock((void *)SCP_A_ID)) {
		/* leave without doing scp_awake_unlock, since the function trigger warning */
		mutex_unlock(&audio_tx_lock);
		return MBOX_PLT_ERR;
	}

	if (mtk_mbox_check_send_irq(mbdev, pin_send->mbox, pin_send->pin_index)) {
		ret = MBOX_PIN_BUSY;
		goto EXIT;
	}

	ret = mtk_mbox_write_hd(mbdev, pin_send->mbox, pin_send->offset, msg);
	if (ret)
		goto EXIT;

	dsb(SY);

	ret = mtk_mbox_trigger_irq(mbdev, pin_send->mbox, 0x1 << pin_send->pin_index);
	if (!wait || ret)
		goto EXIT;

	ts = ktime_get();
	while (mtk_mbox_check_send_irq(mbdev, pin_send->mbox, pin_send->pin_index)) {
		if (ktime_us_delta(ktime_get(), ts) > 1000LL) {/* 1 ms */
			pr_warn("%s, time_ipc_us > 1000", __func__);
			break;
		}
	}
EXIT:
	if (ret && ret != MBOX_PIN_BUSY)
		pr_info("%s() fail,mbox %d, mbox error = %d\n", __func__, pin_send->mbox, ret);

	/* TODO : maybe move to audio_ipi_queue */
	scp_awake_unlock((void *)SCP_A_ID);

	mutex_unlock(&audio_tx_lock);
	return ret;
}

static bool audio_mbox_table_init(struct mtk_mbox_device *mbdev, struct platform_device *pdev)
{
	struct mtk_mbox_pin_send *tx = mbdev->pin_send_table;
	struct mtk_mbox_pin_recv *rx = mbdev->pin_recv_table;
	struct device_node *node = pdev->dev.of_node;
	bool legacy = of_device_is_compatible(node, "mediatek,scp_audio_mbox");

	/* MT6789 provides a single 256-byte window with no mbox-num property. */
	mbdev->count = legacy ? 1 : AUDIO_TOTAL_MBOX;
	if (of_property_present(node, "mbox-num") &&
	    of_property_read_u32(node, "mbox-num", &mbdev->count))
		return false;
	if (legacy && mbdev->count != 1)
		return false;
	if (mbdev->count <= 0 || mbdev->count > AUDIO_TOTAL_MBOX) {
		pr_warn("[audio_mbox] mbox-num %d invalid\n", mbdev->count);
		return false;
	}

	tx->msg_size = mbdev->count == 1 ? AUDIO_MBOX_SLOT_SIZE_1CH : AUDIO_MBOX_SEND_SLOT_SIZE;
	rx->msg_size = mbdev->count == 1 ? AUDIO_MBOX_SLOT_SIZE_1CH : AUDIO_MBOX_RECV_SLOT_SIZE;
	rx->mbox = mbdev->count - 1;
	rx->offset = mbdev->count == 1 ? AUDIO_MBOX_RECV_SLOT_OFFSET_1CH :
					 AUDIO_MBOX_RECV_SLOT_OFFSET;
	scp_audio_fs_mdev.name = legacy ? "scp_audio_ipi" : "adsp_in_scp";
	return true;
}

/* mtk_mbox_probe uses request_irq; mappings alone are device managed. */
static void audio_mbox_free_irqs(unsigned int count)
{
	while (count) {
		struct mtk_mbox_info *info = &audio_mbox_table[--count];

		if (test_and_clear_bit(count, &wake_enabled))
			disable_irq_wake(info->irq_num);
		free_irq(info->irq_num, info);
		info->enable = false;
	}
}

static int scp_audio_mbox_dev_probe(struct platform_device *pdev)
{
	struct mtk_mbox_device *mbdev = &audio_mboxdev;
	struct resource *res;
	unsigned int idx;
	char name[32];
	int ret;

	guard(mutex)(&audio_probe_lock);
	if (init_done)
		return -EBUSY;
	if (!audio_mbox_table_init(mbdev, pdev))
		return -EINVAL;

	for (idx = 0; idx < mbdev->count; idx++) {
		snprintf(name, sizeof(name), "mbox%u_base", idx);
		res = platform_get_resource_byname(pdev, IORESOURCE_MEM, name);
		if (!res || resource_size(res) != sizeof(audio_mbox_pin_buf)) {
			ret = -EINVAL;
			goto free_irqs;
		}
		ret = mtk_mbox_probe(pdev, mbdev, idx);
		if (ret) {
			ret = -ENODEV;
			goto free_irqs;
		}
		if (IS_ERR_OR_NULL(mbdev->info_table[idx].base)) {
			ret = -ENODEV;
			idx++;
			goto free_irqs;
		}
		if (!enable_irq_wake(mbdev->info_table[idx].irq_num))
			set_bit(idx, &wake_enabled);
	}

	ret = misc_register(&scp_audio_fs_mdev);
	if (ret)
		goto free_irqs;

	ret = device_create_file(scp_audio_fs_mdev.this_device, &dev_attr_audio_ipi_test);
	if (ret) {
		misc_deregister(&scp_audio_fs_mdev);
		goto free_irqs;
	}
	if (!of_device_is_compatible(pdev->dev.of_node, "mediatek,scp_audio_mbox"))
		audio_debug = debugfs_create_file("audiodsp0", 0644, NULL, NULL,
						 &scp_audio_debug_ops);
	mutex_lock(&audio_tx_lock);
	WRITE_ONCE(init_done, true);
	mutex_unlock(&audio_tx_lock);
	return 0;

free_irqs:
	audio_mbox_free_irqs(idx);
	return ret;
}

static void scp_audio_mbox_dev_remove(struct platform_device *pdev)
{
	guard(mutex)(&audio_probe_lock);
	mutex_lock(&audio_tx_lock);
	WRITE_ONCE(init_done, false);
	mutex_unlock(&audio_tx_lock);
	device_remove_file(scp_audio_fs_mdev.this_device, &dev_attr_audio_ipi_test);
	misc_deregister(&scp_audio_fs_mdev);
	debugfs_remove(audio_debug);
	audio_debug = NULL;
	audio_mbox_free_irqs(audio_mboxdev.count);
}

static const struct of_device_id scp_audio_mbox_dt_match[] = {
	{ .compatible = "mediatek,scp_audio_mbox", },
	{ .compatible = "mediatek,scp-audio-mbox", },
	{},
};
MODULE_DEVICE_TABLE(of, scp_audio_mbox_dt_match);

static struct platform_driver scp_audio_mbox_driver = {
	.driver = {
		   .name = "scp-audio-mbox",
		   .owner = THIS_MODULE,
		   .of_match_table = scp_audio_mbox_dt_match,
	},
	.probe = scp_audio_mbox_dev_probe,
	.remove = scp_audio_mbox_dev_remove,
};

module_platform_driver(scp_audio_mbox_driver);

MODULE_DESCRIPTION("Mediatek common driver for scp audio mbox");
MODULE_AUTHOR("Chien-wei Hsu <chien-Wei.Hsu@mediatek.com>");
MODULE_LICENSE("GPL v2");

