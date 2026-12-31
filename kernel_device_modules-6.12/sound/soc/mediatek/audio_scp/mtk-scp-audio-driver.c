// SPDX-License-Identifier: GPL-2.0
//
// Copyright (c) 2018 MediaTek Inc.
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/pm_runtime.h>
#include <sound/soc.h>
#include "mtk-scp-audio-base.h"
#include <audio_task_manager.h>
#include "scp_audio_ipi.h"
#include "scp.h"
#include "mtk-scp-audio-pcm.h"
#include "mtk-scp-audio-mem-control.h"

#define SND_SCP_AUDIO_DTS_SIZE (4)
#define MTK_PCM_RATES (SNDRV_PCM_RATE_8000_48000 |\
		       SNDRV_PCM_RATE_88200 |\
		       SNDRV_PCM_RATE_96000 |\
		       SNDRV_PCM_RATE_176400 |\
		       SNDRV_PCM_RATE_192000)

#define MTK_PCM_FORMATS (SNDRV_PCM_FMTBIT_S16_LE |\
			 SNDRV_PCM_FMTBIT_S24_LE |\
			 SNDRV_PCM_FMTBIT_S32_LE)
static struct mtk_scp_audio_base *local_scp_audio;
static DEFINE_MUTEX(scp_audio_bind_lock);

static const struct snd_pcm_hardware scp_audio_hardware = {
	.info = (SNDRV_PCM_INFO_MMAP |
		 SNDRV_PCM_INFO_NO_PERIOD_WAKEUP |
		 SNDRV_PCM_INFO_INTERLEAVED |
		 SNDRV_PCM_INFO_RESUME |
		 SNDRV_PCM_INFO_MMAP_VALID),
	.formats = MTK_PCM_FORMATS,
	.rates = MTK_PCM_RATES,
	.period_bytes_min = 256,
	.period_bytes_max = 4 * 48 * 1024,
	.periods_min = 2,
	.periods_max = 4096,
	.buffer_bytes_max = 4 * 48 * 1024,
	.fifo_size = 0,
};

void *get_scp_audio_base(void)
{
	/* Readers must see the pool and callbacks initialized by probe. */
	return smp_load_acquire(&local_scp_audio);
}
EXPORT_SYMBOL(get_scp_audio_base);

static void scp_audio_drop_pool(struct mtk_scp_audio_base *audio)
{
	guard(mutex)(&scp_audio_mem_lock);
	/* Withdraw the instance after both RX paths have been drained. */
	smp_store_release(&local_scp_audio, NULL);
	scp_audio_free_message_pool(audio);
}

/* user-space event notify */
static int scp_user_event_notify(struct notifier_block *nb,
				 unsigned long event, void *ptr)
{
	struct mtk_scp_audio_base *scp_audio = get_scp_audio_base();
	struct device *dev;
	int ret = 0;

	if (!scp_audio)
		return NOTIFY_DONE;
	dev = scp_audio->dev;
	if (!dev)
		return NOTIFY_DONE;

	switch (event) {
	case SCP_EVENT_STOP:
		pr_info("%s(), SCP_EVENT_STOP\n", __func__);
		ret = kobject_uevent(&dev->kobj, KOBJ_OFFLINE);
		break;
	case SCP_EVENT_READY:
		pr_info("%s(), SCP_EVENT_READY\n", __func__);
		ret = kobject_uevent(&dev->kobj, KOBJ_ONLINE);
		break;
	default:
		pr_info("%s, ignore event %lu", __func__, event);
		break;
	}

	if (ret)
		pr_info("%s, uevnet(%lu) fail, ret %d", __func__, event, ret);

	return NOTIFY_OK;
}

static struct notifier_block scp_uevent_notifier = {
	.notifier_call = scp_user_event_notify,
};

static struct notifier_block scp_audio_recover_notifier = {
	.notifier_call = scp_audio_pcm_recover_event,
};

static int scp_audio_dev_probe(struct platform_device *pdev)
{
	struct mtk_scp_audio_base *scp_audio;
	struct scp_audio_task_attr task_attr = {};
	struct device *dev = &pdev->dev;
	int ret;

	if (!is_audio_mbox_init_done())
		return dev_err_probe(dev, -ENODEV, "SCP audio mailbox unavailable\n");
	if (of_property_count_u32_elems(dev->of_node, "scp-spk-process-enable") !=
	    SND_SCP_AUDIO_DTS_SIZE)
		return dev_err_probe(dev, -EINVAL, "expected enable, DL, UL and reference\n");

	ret = of_property_read_u32_array(pdev->dev.of_node,
					 "scp-spk-process-enable",
					 (unsigned int *)&task_attr,
					 SND_SCP_AUDIO_DTS_SIZE);
	if (ret)
		return dev_err_probe(&pdev->dev, ret,
				     "missing scp-spk-process-enable configuration\n");
#ifdef MTK_AUDIO_IPI_X6833B
	if (task_attr.default_enable > 1 || task_attr.dl_memif != 4 ||
	    task_attr.ul_memif != 15 || task_attr.ref_memif != 19)
		return dev_err_probe(dev, -EINVAL, "unexpected MT6789 speaker routing\n");
#endif

	scp_audio = devm_kzalloc(&pdev->dev, sizeof(struct mtk_scp_audio_base),
				 GFP_KERNEL);
	if (!scp_audio)
		return -ENOMEM;

	scp_audio->dl_memif = task_attr.dl_memif;
	scp_audio->ul_memif = task_attr.ul_memif;
	scp_audio->ref_memif = task_attr.ref_memif;

	ret = scp_audio_dai_register(pdev, scp_audio);
	if (ret)
		return ret;
	scp_audio->scp_audio_hardware = &scp_audio_hardware;

	scp_audio->dev = dev;

	scp_audio->request_dram_resource = scp_audio_dram_request;
	scp_audio->release_dram_resource = scp_audio_dram_release;

	scp_audio->ipi_ops.ipi_message_callback = scp_audio_pcm_ipi_recv;
	scp_audio->ipi_ops.ipi_handler = scp_aud_ipi_handler;

	/* The public AFE helpers have no device argument. Publish one complete
	 * set of buffers, before the transport can deliver READY or an IRQ.
	 */
	guard(mutex)(&scp_audio_bind_lock);
	if (local_scp_audio)
		return -EBUSY;
	ret = scp_audio_init_pool(scp_audio);
	if (ret)
		return dev_err_probe(dev, ret, "SCP audio reserved memory unavailable\n");
	init_scp_spk_process_enable(task_attr.default_enable);
	platform_set_drvdata(pdev, scp_audio);
	pm_runtime_enable(dev);
	/* Pair with get_scp_audio_base() in the AFE and notifier paths. */
	smp_store_release(&local_scp_audio, scp_audio);
	ret = scp_audio_attach(scp_audio);
	if (ret)
		goto release;
	ret = audio_scp_register_client(&scp_audio_recover_notifier);
	if (ret)
		goto detach;
	ret = audio_scp_register_client(&scp_uevent_notifier);
	if (ret)
		goto remove_recovery;
	ret = snd_soc_register_component(dev, &mtk_scp_audio_pcm_platform,
					 scp_audio->dai_drivers, scp_audio->num_dai_drivers);
	if (!ret)
		return 0;
	audio_scp_unregister_client(&scp_uevent_notifier);
remove_recovery:
	audio_scp_unregister_client(&scp_audio_recover_notifier);
detach:
	scp_audio_detach(scp_audio);
release:
	scp_audio_drop_pool(scp_audio);
	pm_runtime_disable(dev);
	platform_set_drvdata(pdev, NULL);
	return dev_err_probe(dev, ret, "SCP audio setup failed\n");
}

static void scp_audio_dev_remove(struct platform_device *pdev)
{
	struct mtk_scp_audio_base *audio = platform_get_drvdata(pdev);

	guard(mutex)(&scp_audio_bind_lock);
	audio_scp_unregister_client(&scp_uevent_notifier);
	audio_scp_unregister_client(&scp_audio_recover_notifier);
	scp_audio_detach(audio);
	snd_soc_unregister_component(&pdev->dev);
	mtk_reset_scp_audio_sharemem();
	scp_audio_drop_pool(audio);
	pm_runtime_disable(&pdev->dev);
	platform_set_drvdata(pdev, NULL);
}

static const struct of_device_id scp_audio_dt_match[] = {
	{ .compatible = "mediatek,snd_scp_audio", },
	{},
};
MODULE_DEVICE_TABLE(of, scp_audio_dt_match);

static struct platform_driver scp_audio_driver = {
	.driver = {
		   .name = "snd_scp_audio",
		   .owner = THIS_MODULE,
		   .of_match_table = scp_audio_dt_match,
	},
	.probe = scp_audio_dev_probe,
	.remove = scp_audio_dev_remove,
};

module_platform_driver(scp_audio_driver);

MODULE_DESCRIPTION("Mediatek ALSA SoC platform driver for scp audio");
MODULE_AUTHOR("Zhixiong Wang <zhixiong.wang@mediatek.com>");
MODULE_LICENSE("GPL v2");
