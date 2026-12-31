// SPDX-License-Identifier: GPL-2.0
//
// mtk-scp-audio-mem-control.c --  Mediatek scp audio memory control
//
// Copyright (c) 2018 MediaTek Inc.
// Author: Zhixiong <Zhixiong.Wang@mediatek.com>

/* platform related header file*/
#include "scp.h"
#include "mtk-scp-audio-mem-control.h"
#include "mtk-scp-audio-pcm.h"

static DEFINE_MUTEX(scp_audio_mutex_request_dram);
DEFINE_MUTEX(scp_audio_mem_lock);

/* The AFE can outlive the speaker component during card removal. Keep the
 * pool until its last hw_free, and do not reuse the same RAM in the interim.
 */
static struct gen_pool *retired_pool;
static struct scp_afe_buffer {
	struct snd_pcm_substream *owner;
	unsigned long addr;
	size_t bytes;
} afe_buffers[3]; /* DL, UL, reference */

/*
 * gen_pool_create - create a new special memory pool
 * @min_alloc_order: log base 2 of number of bytes each bitmap bit represents
 * @nid: node id of the node the pool structure should be allocated on, or -1
 */
static int scp_aud_gen_pool_create(struct mtk_scp_audio_base *scp_audio,
				   int min_alloc_order, int nid)
{
	int ret = 0;
	unsigned long va_start;
	size_t va_chunk;
	struct gen_pool *genpool;
	struct scp_audio_reserve_mem *scp_audio_rsv_mem;

	if (!scp_audio)
		return -ENODEV;
	if (min_alloc_order <= 0 || min_alloc_order >= BITS_PER_LONG)
		return -EINVAL;
	if (scp_audio->genpool)
		return -EBUSY;
	scp_audio_rsv_mem = &scp_audio->rsv_mem;
	va_start = scp_audio_rsv_mem->va_addr;
	va_chunk = scp_audio_rsv_mem->size;
	if (!va_start || !va_chunk ||
	    !IS_ALIGNED(va_start, 1UL << min_alloc_order) ||
	    !IS_ALIGNED(scp_audio_rsv_mem->phy_addr, 1UL << min_alloc_order) ||
	    !IS_ALIGNED(va_chunk, 1UL << min_alloc_order))
		return -EINVAL;

	genpool = gen_pool_create(min_alloc_order, nid);
	if (!genpool)
		return -ENOMEM;

	ret = gen_pool_add_virt(genpool, va_start, scp_audio_rsv_mem->phy_addr,
				va_chunk, nid);
	if (ret) {
		gen_pool_destroy(genpool);
		return ret;
	}

	scp_audio->genpool = genpool;
	return ret;
}

/* Called after detaching both transports and unregistering the ASoC component. */
void scp_audio_free_message_pool(struct mtk_scp_audio_base *scp_audio)
{
	struct gen_pool *pool = scp_audio->genpool;
	unsigned int id;

	lockdep_assert_held(&scp_audio_mem_lock);
	if (!pool)
		return;
	for (id = 0; id < SCP_AUD_TASK_DAI_NUM; id++) {
		struct scp_aud_task_base *task = &scp_audio->task_base[id];
		struct audio_dsp_dram *a2d = &task->msg_atod_share_buf;
		struct audio_dsp_dram *d2a = &task->msg_dtoa_share_buf;

		scp_audio_free_sharemem_ring(task, pool);
		if (a2d->va_addr)
			gen_pool_free(pool, a2d->va_addr, a2d->size);
		if (d2a->va_addr)
			gen_pool_free(pool, d2a->va_addr, d2a->size);
		memset(a2d, 0, sizeof(*a2d));
		memset(d2a, 0, sizeof(*d2a));
	}
	if (gen_pool_avail(pool) != gen_pool_size(pool))
		retired_pool = pool;
	else
		gen_pool_destroy(pool);
	scp_audio->genpool = NULL;
}

static int init_pool_locked(struct mtk_scp_audio_base *scp_audio)
{
	struct scp_audio_reserve_mem *scp_audio_rsv_mem;
	struct scp_aud_task_base *task_base;
	enum scp_reserve_mem_id_t id = SCP_SPK_MEM_ID;
	unsigned long vaddr;
	dma_addr_t paddr;
	int ret;

	lockdep_assert_held(&scp_audio_mem_lock);
	if (!scp_audio)
		return -ENODEV;
	if (retired_pool || scp_audio->genpool)
		return -EBUSY;
	scp_audio_rsv_mem = &scp_audio->rsv_mem;

#ifdef MTK_AUDIO_IPI_X6833B
	/* MT6789 firmware predates AOV. Only the 5.10 table ends in a
	 * 100 KiB speaker pool at 13 with no region 14.
	 */
	static_assert(SCP_AOV_MEM_ID == 13 && SCP_SPK_MEM_ID == 14);
	id = SCP_AOV_MEM_ID;
	if (scp_get_reserve_mem_size(id) != 0x19000 || scp_get_reserve_mem_size(SCP_SPK_MEM_ID))
		return -EINVAL;
#endif
	scp_audio_rsv_mem->phy_addr = scp_get_reserve_mem_phys(id);
	scp_audio_rsv_mem->va_addr = scp_get_reserve_mem_virt(id);
	scp_audio_rsv_mem->vir_addr = (unsigned char *)scp_audio_rsv_mem->va_addr;
	scp_audio_rsv_mem->size = scp_get_reserve_mem_size(id);

	if (!scp_audio_rsv_mem->phy_addr) {
		pr_info("%s(), scp audio rsv mem phy_addr error\n", __func__);
		return -ENODEV;
	}

	if (!scp_audio_rsv_mem->vir_addr) {
		pr_info("%s(), scp audio rsv mem phy_addr vir_addr error\n", __func__);
		return -ENODEV;
	}

	if (!scp_audio_rsv_mem->size) {
		pr_info("%s(), scp audio rsv mem phy_addr size error\n", __func__);
		return -ENODEV;
	}

	ret = scp_aud_gen_pool_create(scp_audio, MIN_SCP_AUD_SHIFT, -1);
	if (ret)
		return ret;
	memset_io((void *)scp_audio_rsv_mem->vir_addr, 0, scp_audio_rsv_mem->size);

	task_base = &scp_audio->task_base[SCP_AUD_TASK_SPK_PROCESS_ID];
	spin_lock_init(&task_base->ringbuf_lock);
	vaddr = gen_pool_alloc(scp_audio->genpool, A2D_SHAREMEM_SIZE);
	if (!vaddr) {
		pr_info("%s(), alloc ATOD mem vaddr Fail!!!\n", __func__);
		ret = -ENOMEM;
		goto free_pool;
	}

	paddr = gen_pool_virt_to_phys(scp_audio->genpool, vaddr);
	task_base->msg_atod_share_buf.phy_addr = paddr;
	task_base->msg_atod_share_buf.va_addr = vaddr;
	task_base->msg_atod_share_buf.vir_addr = (char *)vaddr;
	task_base->msg_atod_share_buf.size = A2D_SHAREMEM_SIZE;

	vaddr = gen_pool_alloc(scp_audio->genpool, D2A_SHAREMEM_SIZE);
	if (!vaddr) {
		pr_info("%s(), alloc DTOA mem vaddr Fail!!!\n", __func__);
		ret = -ENOMEM;
		goto free_pool;
	}

	paddr = gen_pool_virt_to_phys(scp_audio->genpool, vaddr);
	task_base->msg_dtoa_share_buf.phy_addr = paddr;
	task_base->msg_dtoa_share_buf.va_addr = vaddr;
	task_base->msg_dtoa_share_buf.vir_addr = (char *)vaddr;
	task_base->msg_dtoa_share_buf.size = D2A_SHAREMEM_SIZE;

	return 0;
free_pool:
	scp_audio_free_message_pool(scp_audio);
	return ret;
}

int scp_audio_init_pool(struct mtk_scp_audio_base *audio)
{
	guard(mutex)(&scp_audio_mem_lock);
	return init_pool_locked(audio);
}

int mtk_scp_audio_init_mem(void)
{
	guard(mutex)(&scp_audio_mem_lock);
	return init_pool_locked(get_scp_audio_base());
}
EXPORT_SYMBOL_GPL(mtk_scp_audio_init_mem);

static struct scp_afe_buffer *find_buffer(struct snd_pcm_substream *substream)
{
	int i;

	lockdep_assert_held(&scp_audio_mem_lock);
	if (!substream || !substream->runtime)
		return NULL;
	for (i = 0; i < ARRAY_SIZE(afe_buffers); i++)
		if (afe_buffers[i].owner == substream)
			return &afe_buffers[i];
	return NULL;
}

bool is_scp_genpool_addr_valid(struct snd_pcm_substream *substream)
{
	struct scp_afe_buffer *buf;

	guard(mutex)(&scp_audio_mem_lock);
	buf = find_buffer(substream);
	return buf && (unsigned long)substream->runtime->dma_area == buf->addr;
}
EXPORT_SYMBOL(is_scp_genpool_addr_valid);

int scp_audio_allocate_sharemem_ring(struct scp_aud_task_base *taskbase,
				     unsigned int size,
				     struct gen_pool *genpool)
{
	struct ringbuf_bridge *buf_bridge;
	struct RingBuf *ring_buf;
	unsigned long vaddr;
	dma_addr_t paddr;

	if (!taskbase || !genpool || !size || size > INT_MAX)
		return -EINVAL;
	if (taskbase->ring_share_buf.va_addr)
		return -EBUSY;

	buf_bridge = &(taskbase->share_hw_buf.aud_buffer.buf_bridge);
	ring_buf = &taskbase->ring_buf;

	/* allocate VA with gen pool */
	vaddr = gen_pool_alloc(genpool, size);
	if (!vaddr)
		return -ENOMEM;

	paddr = gen_pool_virt_to_phys(genpool, vaddr);
	if (!paddr || paddr == (phys_addr_t)-1) {
		gen_pool_free(genpool, vaddr, size);
		return -EFAULT;
	}

	taskbase->ring_share_buf.phy_addr = paddr;
	taskbase->ring_share_buf.va_addr = vaddr;
	taskbase->ring_share_buf.vir_addr = (char *)vaddr;
	taskbase->ring_share_buf.size = size;

	init_ring_buf(ring_buf, (char *)vaddr, size);
	init_ring_buf_bridge(buf_bridge, (unsigned long long)paddr, size);

	return 0;
}
EXPORT_SYMBOL(scp_audio_allocate_sharemem_ring);

int scp_audio_free_sharemem_ring(struct scp_aud_task_base *taskbase,
				 struct gen_pool *genpool)
{
	struct audio_dsp_dram *buf;

	if (!taskbase || !genpool)
		return -EINVAL;
	buf = &taskbase->ring_share_buf;
	if (!buf->va_addr)
		return 0;
	if (!buf->size || !gen_pool_has_addr(genpool, buf->va_addr, buf->size))
		return -EINVAL;
	/* Clear before releasing the allocation to other streams. */
	RingBuf_Bridge_Clear(&taskbase->share_hw_buf.aud_buffer.buf_bridge);
	RingBuf_Clear(&taskbase->ring_buf);
	gen_pool_free(genpool, buf->va_addr, buf->size);
	memset(buf, 0, sizeof(*buf));

	return 0;
}
EXPORT_SYMBOL(scp_audio_free_sharemem_ring);

int mtk_scp_allocate_mem(struct snd_pcm_substream *substream, unsigned int size)
{
	struct mtk_scp_audio_base *scp_audio;
	struct snd_soc_pcm_runtime *rtd;
	struct snd_dma_buffer *dma_buf;
	struct scp_afe_buffer *buf;
	unsigned long vaddr;
	dma_addr_t paddr;
	int id;

	guard(mutex)(&scp_audio_mem_lock);
	scp_audio = get_scp_audio_base();
	if (!scp_audio || !scp_audio->genpool)
		return -ENODEV;
	if (!substream || !substream->runtime || !substream->pcm ||
	    !substream->pcm->card || !size || size > scp_audio->rsv_mem.size)
		return -EINVAL;
	rtd = substream->private_data;
	if (!rtd || !rtd->dais || !snd_soc_rtd_to_cpu(rtd, 0))
		return -EINVAL;
	id = snd_soc_rtd_to_cpu(rtd, 0)->id;
	if (id == scp_audio->dl_memif)
		buf = &afe_buffers[0];
	else if (id == scp_audio->ul_memif)
		buf = &afe_buffers[1];
	else if (id == scp_audio->ref_memif)
		buf = &afe_buffers[2];
	else
		return -EINVAL;
	if (buf->owner || find_buffer(substream))
		return -EBUSY;

	vaddr = gen_pool_alloc(scp_audio->genpool, size);
	if (!vaddr)
		return -ENOMEM;

	paddr = gen_pool_virt_to_phys(scp_audio->genpool, vaddr);
	if (!paddr || paddr == (phys_addr_t)-1) {
		gen_pool_free(scp_audio->genpool, vaddr, size);
		return -EFAULT;
	}

	buf->owner = substream;
	buf->addr = vaddr;
	buf->bytes = size;
	dma_buf = &substream->dma_buffer;
	dma_buf->dev.type = SNDRV_DMA_TYPE_DEV;
	dma_buf->dev.dev = substream->pcm->card->dev;
	dma_buf->private_data = NULL;
	dma_buf->bytes = size;
	dma_buf->addr = paddr;
	dma_buf->area = (char *)vaddr;
	substream->runtime->dma_addr = dma_buf->addr;
	substream->runtime->dma_area = dma_buf->area;
	substream->runtime->dma_bytes = size;
	return 0;
}
EXPORT_SYMBOL_GPL(mtk_scp_allocate_mem);

int mtk_scp_free_mem(struct snd_pcm_substream *substream)
{
	struct mtk_scp_audio_base *scp_audio;
	struct scp_afe_buffer *buf;
	struct gen_pool *genpool;

	guard(mutex)(&scp_audio_mem_lock);
	scp_audio = get_scp_audio_base();
	genpool = scp_audio ? scp_audio->genpool : retired_pool;
	if (!genpool)
		return -ENODEV;
	buf = find_buffer(substream);
	if (!buf || (unsigned long)substream->runtime->dma_area != buf->addr)
		return -EINVAL;
	gen_pool_free(genpool, buf->addr, buf->bytes);
	memset(buf, 0, sizeof(*buf));
	substream->runtime->dma_area = NULL;
	substream->runtime->dma_addr = 0;
	substream->runtime->dma_bytes = 0;
	release_snd_dmabuffer(&substream->dma_buffer);
	if (retired_pool && gen_pool_avail(genpool) == gen_pool_size(genpool)) {
		retired_pool = NULL;
		gen_pool_destroy(genpool);
	}

	return 0;
}
EXPORT_SYMBOL_GPL(mtk_scp_free_mem);

/* todo dram ?*/
int scp_audio_dram_request(struct device *dev)
{
	struct mtk_scp_audio_base *scp_audio = dev_get_drvdata(dev);

	mutex_lock(&scp_audio_mutex_request_dram);

	scp_audio->dram_resource_counter++;
	mutex_unlock(&scp_audio_mutex_request_dram);
	return 0;
}

int scp_audio_dram_release(struct device *dev)
{
	struct mtk_scp_audio_base *scp_audio = dev_get_drvdata(dev);

	mutex_lock(&scp_audio_mutex_request_dram);
	scp_audio->dram_resource_counter--;

	if (scp_audio->dram_resource_counter < 0) {
		dev_info(dev, "%s(), scp_audio_dram_resource_counter %d\n",
			 __func__, scp_audio->dram_resource_counter);
		scp_audio->dram_resource_counter = 0;
	}
	mutex_unlock(&scp_audio_mutex_request_dram);
	return 0;
}

