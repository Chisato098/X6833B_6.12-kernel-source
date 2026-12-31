// SPDX-License-Identifier: GPL-2.0-only
/* ASoC machine for the opt-in RAM speaker tree. No analog codec or physical DMA. */
#include <linux/delay.h>
#include <linux/irq.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include "mtk-scp-audio-pcm.h"
#include "mtk-scp-audio-mem-control.h"
#include "scp.h"

enum test_mode { PLAY, RESERVE_PIN, HOLD_BUFFER };
static unsigned int mode;
module_param(mode, uint, 0444);

static struct mtk_mbox_pin_recv *pin;
static struct mtk_mbox_info *box;
static u32 reserved[8];
static struct platform_device *machine;
static struct mtk_base_afe_memif memif[20];
static struct mtk_base_afe afe = { .memif = memif, .memif_size = ARRAY_SIZE(memif) };
static struct snd_soc_dai dai;
static struct snd_soc_dai *dais[] = { &dai };
static struct snd_soc_pcm_runtime rtd = { .dais = dais };
static struct snd_pcm_runtime runtime;
static struct snd_card sound_card;
static struct snd_pcm device = { .card = &sound_card };
static struct snd_pcm_substream stream = {
	.private_data = &rtd, .pcm = &device, .runtime = &runtime,
};

SND_SOC_DAILINK_DEFS(speaker,
	DAILINK_COMP_ARRAY(COMP_CPU("audio_task_spk_process")),
	DAILINK_COMP_ARRAY(COMP_DUMMY()),
	DAILINK_COMP_ARRAY(COMP_EMPTY()));

static struct snd_soc_dai_link link = {
	.name = "RAM speaker", .stream_name = "RAM speaker", .playback_only = 1,
	SND_SOC_DAILINK_REG(speaker),
};
static struct snd_soc_card card = {
	.name = "X6833B-RAM", .owner = THIS_MODULE, .dai_link = &link, .num_links = 1,
};

static int check_pool(struct mtk_scp_audio_base *audio)
{
	struct scp_aud_task_base *task = &audio->task_base[0];
	struct gen_pool *pool = audio->genpool;
	u64 phys = scp_get_reserve_mem_phys(13);

	if (phys != 0x73780a00 || audio->rsv_mem.phy_addr != phys ||
	    !pool || gen_pool_size(pool) != 0x19000 || gen_pool_avail(pool) != 0x18e00 ||
	    task->msg_atod_share_buf.phy_addr != phys || task->msg_atod_share_buf.size != 128 ||
	    task->msg_dtoa_share_buf.phy_addr != phys + 256 || task->msg_dtoa_share_buf.size != 128 ||
	    task->ring_share_buf.size || task->ring_buf.pBufBase || audio->dram_resource_counter ||
	    task->substream || mtk_get_ipi_buf_scene_rv() != 37 || get_scene_by_daiid(0) != 37 ||
	    audio->dl_memif != 4 || audio->ul_memif != 15 || audio->ref_memif != 19 ||
	    pin->prdata != audio || !pin->pin_buf || !pin->mbox_pin_cb ||
	    mtk_scp_audio_init_mem() != -EBUSY)
		return -EPROTO;
	return 0;
}

static int test_buffers(struct mtk_scp_audio_base *audio)
{
	struct scp_aud_task_base *task = &audio->task_base[0];
	struct gen_pool *pool = audio->genpool;
	static const unsigned int routes[] = { 4, 15, 19 };
	int i, ret;

	if (scp_audio_allocate_sharemem_ring(task, 0, pool) != -EINVAL ||
	    scp_audio_allocate_sharemem_ring(task, 0x19000, pool) != -ENOMEM ||
	    scp_audio_allocate_sharemem_ring(task, 4097, pool))
		return -EINVAL;
	if (gen_pool_avail(pool) != 0x17d00 || task->ring_share_buf.phy_addr != 0x73780c00 ||
	    scp_audio_allocate_sharemem_ring(task, 1024, pool) != -EBUSY ||
	    scp_audio_free_sharemem_ring(task, pool) || scp_audio_free_sharemem_ring(task, pool))
		return -EPROTO;
	dai.id = 20;
	if (mtk_scp_allocate_mem(&stream, 512) != -EINVAL ||
	    afe_pcm_ipi_to_scp(AUDIO_DSP_TASK_PCM_HWPARAM, &stream, NULL, &dai, &afe) != -EINVAL)
		return -EPROTO;
	for (i = 0; i < ARRAY_SIZE(routes); i++) {
		dai.id = routes[i];
		ret = mtk_scp_allocate_mem(&stream, 513);
		if (ret)
			return ret;
		if (!is_scp_genpool_addr_valid(&stream) || runtime.dma_addr != 0x73780c00 ||
		    runtime.dma_bytes != 513 || mtk_scp_allocate_mem(&stream, 513) != -EBUSY ||
		    gen_pool_avail(pool) != 0x18b00)
			return -EPROTO;
		/* ALSA may have changed dma_bytes before returning a buffer. */
		runtime.dma_bytes = 256;
		if (mtk_scp_free_mem(&stream) || is_scp_genpool_addr_valid(&stream) ||
		    mtk_scp_free_mem(&stream) != -EINVAL || runtime.dma_area || stream.dma_buffer.area)
			return -EPROTO;
	}
	return check_pool(audio);
}

static int consume(u32 scene, u64 addr)
{
	void __iomem *base = box->base + pin->offset * MBOX_SLOT_SIZE;
	unsigned int before = READ_ONCE(pin->recv_record.recv_irq_count);
	unsigned long end = jiffies + HZ;
	int ret;

	writel(scene, base);
	writel(AUDIO_DSP_TASK_DL_CONSUME_DATA, base + 4);
	writeq(addr, base + 8);
	memset_io(base + 16, 0xa5, 16);
	writel(BIT(pin->pin_index), box->clr_irq_reg);
	ret = irq_set_irqchip_state(box->irq_num, IRQCHIP_STATE_PENDING, true);
	while (!ret && READ_ONCE(pin->recv_record.recv_irq_count) == before) {
		if (time_after(jiffies, end))
			ret = -ETIMEDOUT;
		usleep_range(50, 100);
	}
	synchronize_irq(box->irq_num);
	writel(0, box->clr_irq_reg);
	if (!ret && memchr_inv(pin->pin_buf + 16, 0xa5, 16))
		ret = -EBADMSG;
	return ret;
}

static int run(const char *value, const struct kernel_param *kp)
{
	struct mtk_scp_audio_base *audio = get_scp_audio_base();
	struct scp_aud_task_base *task;
	struct RingBuf *ring;
	u64 addr;
	int i;

	if (!audio || !machine || mode != PLAY || pin->prdata != audio)
		return -ENODEV;
	if (sysfs_streq(value, "closed")) {
		if (check_pool(audio) || consume(26, 0x73781000))
			return -EIO;
		pr_notice("VIRT-PCM: closed, late IRQ ignored, pool restored\n");
		return 0;
	}
	if (!sysfs_streq(value, "period"))
		return -EINVAL;
	task = &audio->task_base[0];
	ring = &task->ring_buf;
	addr = task->ring_share_buf.phy_addr;
	if (!task->substream || !snd_pcm_running(task->substream) ||
	    addr != 0x73780c00 || ring->bufLen != 4096 || ring->datacount != 2048 ||
	    ring->pRead != ring->pBufBase || ring->pWrite != ring->pBufBase + 2048 ||
	    audio->dram_resource_counter != 1 || !memif[4].use_scp_share_mem ||
	    !memif[15].use_scp_share_mem || !memif[19].use_scp_share_mem)
		return -EPROTO;
	for (i = 0; i < 2048; i++)
		if ((u8)ring->pBufBase[i] != (u8)(i ^ 0x5a))
			return -EBADMSG;
	/* Reject internal and truncated scenes, then bad and unqueued cursors. */
	if (consume(37, addr + 1024) || consume(282, addr + 1024) || consume(26, addr - 1) ||
	    consume(26, addr + 4097) || consume(26, addr + 3072) || ring->datacount != 2048 ||
	    consume(26, addr + 1024) || ring->datacount != 1024 ||
	    ring->pRead != ring->pBufBase + 1024)
		return -EIO;
	pr_notice("VIRT-PCM: IPI 42, wire scene 26, 1024 bytes consumed, five rejects\n");
	return 0;
}

static const struct kernel_param_ops test_ops = { .set = run };
module_param_cb(test, &test_ops, NULL, 0200);

static int bind(struct platform_device *pdev)
{
	struct mtk_scp_audio_base *audio = get_scp_audio_base();
	int ret;

	if (!audio)
		return -ENODEV;
	card.dev = &pdev->dev;
	sound_card.dev = card.dev;
	afe.dev = card.dev;
	speaker_cpus[0].of_node = audio->dev->of_node;
	speaker_platforms[0].of_node = audio->dev->of_node;
	ret = scp_set_audio_afe(&afe);
	if (!ret)
		ret = test_buffers(audio);
	if (ret) {
		if (is_scp_genpool_addr_valid(&stream))
			mtk_scp_free_mem(&stream);
		return dev_err_probe(card.dev, ret, "AFE or pool mismatch\n");
	}
	pr_notice("VIRT-PCM: two 128-byte descriptors, three AFE routes, pool 102400\n");
	return devm_snd_soc_register_card(card.dev, &card);
}

static struct platform_driver driver = {
	.driver.name = "virt-scp-speaker",
};

static int __init speaker_init(void)
{
	struct mtk_scp_audio_base *audio = get_scp_audio_base();
	int ret;

	if (!of_property_present(of_root, "x6833b,speaker-ram") ||
	    !of_property_present(of_root, "x6833b,scp-ram") ||
	    !of_machine_is_compatible("linux,dummy-virt") || !is_scp_ready(SCP_A_ID) ||
	    !scp_ipidev.ipi_inited || scp_ipidev.mbdev->count != 4)
		return -ENODEV;
	pin = scp_ipidev.table[IPI_IN_RV_SPK_PROCESS].pin_recv;
	box = &scp_ipidev.mbdev->info_table[2];
	if (!pin || pin->mbox != 2 || pin->msg_size != 8 || pin->pin_index > 31 ||
	    pin->offset + 8 > box->slot || box->irq_num <= 0 || !box->base || !box->clr_irq_reg)
		return -EINVAL;
	if (mode == RESERVE_PIN) {
		if (audio || pin->pin_buf || pin->mbox_pin_cb || pin->prdata ||
		    mtk_get_ipi_buf_scene_rv() != -1)
			return -EBUSY;
		disable_irq(box->irq_num);
		ret = mtk_ipi_register(&scp_ipidev, IPI_IN_RV_SPK_PROCESS, NULL, NULL, reserved);
		enable_irq(box->irq_num);
		return ret;
	}
	if (!audio || check_pool(audio))
		return -EPROTO;
	if (mode == HOLD_BUFFER) {
		dai.id = 4;
		return mtk_scp_allocate_mem(&stream, 4096);
	}
	if (mode != PLAY)
		return -EINVAL;
	machine = platform_device_register_simple(driver.driver.name, -1, NULL, 0);
	if (IS_ERR(machine))
		return PTR_ERR(machine);
	ret = platform_driver_probe(&driver, bind);
	if (ret)
		platform_device_unregister(machine);
	return ret;
}

static void __exit speaker_exit(void)
{
	if (mode == RESERVE_PIN) {
		disable_irq(box->irq_num);
		if (pin->pin_buf == reserved && !get_scp_audio_base() &&
		    !mtk_ipi_unregister(&scp_ipidev, IPI_IN_RV_SPK_PROCESS))
			pr_notice("VIRT-PCM: busy pin preserved on probe failure\n");
		enable_irq(box->irq_num);
	} else if (mode == HOLD_BUFFER) {
		if (!get_scp_audio_base() && is_scp_genpool_addr_valid(&stream) &&
		    !mtk_scp_free_mem(&stream) && !is_scp_genpool_addr_valid(&stream))
			pr_notice("VIRT-PCM: last AFE buffer released after unbind\n");
	} else {
		platform_device_unregister(machine);
		platform_driver_unregister(&driver);
	}
}
module_init(speaker_init);
module_exit(speaker_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("X6833B QEMU ASoC and SCP speaker test machine");
