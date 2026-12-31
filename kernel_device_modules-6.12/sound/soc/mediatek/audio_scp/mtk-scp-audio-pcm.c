// SPDX-License-Identifier: GPL-2.0
//
// Copyright (c) 2018 MediaTek Inc.

#include "mtk-scp-audio-pcm.h"
#include "scp_audio_ipi.h"
#include "scp.h"
#include "mtk-scp-audio-mem-control.h"
#include "scp_audio_iter.h"
#include <linux/srcu.h>
#include <audio_ipi_wire.h>
#include <audio_task_manager.h>

static bool rv_standby = true;
static struct mtk_base_afe *audio_afe;
DEFINE_STATIC_SRCU(scp_pcm_readers);
static bool pcm_active;
static unsigned int speaker_irq;
static int mscpSpkProcessEnable;
//#define DEBUG_VERBOSE_IRQ
//#define DEBUG_VERBOSE

static struct snd_soc_dai_driver mtk_scp_audio_dai_driver[] = {
	{
		.name = "audio_task_spk_process",
		.id = SCP_AUD_TASK_SPK_PROCESS_ID,
		.playback = {
				.stream_name = "SCP_SPK_Process",
				.channels_min = 1,
				.channels_max = 2,
				.rates = MTK_PCM_RATES,
				.formats = MTK_PCM_FORMATS,
			},
	},
};

static int scp_audio_task_scence[SCP_AUD_TASK_DAI_NUM] = {
	[SCP_AUD_TASK_SPK_PROCESS_ID]        = TASK_SCENE_RV_SPK_PROCESS,
};

static int scp_audio_feature[SCP_AUD_TASK_DAI_NUM] = {
	[SCP_AUD_TASK_SPK_PROCESS_ID]        = RVSPKPROCESS_FEATURE_ID,
};

static char *scp_task_name[SCP_AUD_TASK_DAI_NUM] = {
	[SCP_AUD_TASK_SPK_PROCESS_ID]         = "spkProcess",
};

int scp_audio_dai_register(struct platform_device *pdev, struct mtk_scp_audio_base *scp_audio)
{
	scp_audio->dai_drivers = mtk_scp_audio_dai_driver;
	scp_audio->num_dai_drivers = ARRAY_SIZE(mtk_scp_audio_dai_driver);

	return 0;
};

static void scp_afe_detach(void *data)
{
	guard(mutex)(&scp_audio_mem_lock);
	if (audio_afe == data)
		audio_afe = NULL;
}

int scp_set_audio_afe(struct mtk_base_afe *afe)
{
	int ret;

	guard(mutex)(&scp_audio_mem_lock);
	if (!afe || !afe->dev || !afe->memif || afe->memif_size <= 0)
		return -EINVAL;
	if (audio_afe)
		return audio_afe == afe ? 0 : -EBUSY;
	ret = devm_add_action(afe->dev, scp_afe_detach, afe);
	if (!ret)
		audio_afe = afe;
	return ret;
}
EXPORT_SYMBOL_GPL(scp_set_audio_afe);

/* scene <--> dai mapping */
int get_scene_by_daiid(int id)
{
	if (id < 0 || id >= SCP_AUD_TASK_DAI_NUM) {
		pr_info("%s(), id err: %d\n", __func__, id);
		return -1;
	}

	return scp_audio_task_scence[id];
}
EXPORT_SYMBOL(get_scene_by_daiid);

int get_daiid_by_scene(int scene)
{
	int id;
	int ret = -1;

	if (scene < 0) {
		pr_info("%s() scene err: %d\n", __func__, scene);
		return -1;
	}

	for (id = 0; id < SCP_AUD_TASK_DAI_NUM; id++) {
		if (scp_audio_task_scence[id] == scene) {
			ret = id;
			break;
		}
	}

	if (ret < 0)
		pr_info("%s() scene is not in scp_audio_task_scence\n",
			__func__);

	return ret;
}
EXPORT_SYMBOL(get_daiid_by_scene);

/* feature <--> dai mapping */
int get_feature_by_daiid(int id)
{
	if (id < 0 || id >= SCP_AUD_TASK_DAI_NUM) {
		pr_info("%s(), id err: %d\n", __func__, id);
		return -1;
	}

	return scp_audio_feature[id];
}

static int scp_dai_by_memif(int id)
{
	struct mtk_scp_audio_base *scp_audio = get_scp_audio_base();

	lockdep_assert_held(&scp_audio_mem_lock);
	if (!scp_audio || id < 0)
		return -1;
	if (id == scp_audio->ul_memif ||
	    id == scp_audio->dl_memif ||
	    id == scp_audio->ref_memif)
		return SCP_AUD_TASK_SPK_PROCESS_ID;
	return -1;
}

int get_daiid_by_afeid(int id)
{
	guard(mutex)(&scp_audio_mem_lock);
	return scp_dai_by_memif(id);
}
EXPORT_SYMBOL(get_daiid_by_afeid);

const char *get_taskname_by_daiid(const int daiid)
{
	if (daiid < 0 || daiid >= SCP_AUD_TASK_DAI_NUM) {
		pr_info("%s(), daiid err: %d\n", __func__, daiid);
		return NULL;
	}

	return scp_task_name[daiid];
}
EXPORT_SYMBOL_GPL(get_taskname_by_daiid);

int get_daiid_by_taskname(const char *task_name)
{
	int ret = -1;
	int id;

	if (!task_name)
		return -EINVAL;

	for (id = 0; id < SCP_AUD_TASK_DAI_NUM; id++) {
		if (strstr(task_name, scp_task_name[id]))
			ret = id;
	}

	if (ret < 0)
		pr_info("%s(), %s has no task id, ret %d",
			__func__, task_name, ret);

	return ret;
}
EXPORT_SYMBOL_GPL(get_daiid_by_taskname);

struct scp_aud_task_base *get_taskbase_by_daiid(const int daiid)
{
	struct mtk_scp_audio_base *scp_audio = get_scp_audio_base();

	if (!scp_audio || daiid < 0 || daiid >= SCP_AUD_TASK_DAI_NUM) {
		pr_info("%s(), daiid err: %d\n", __func__, daiid);
		return NULL;
	}

	return &scp_audio->task_base[daiid];
}

/*
 * common function for IPI message
 */
int mtk_scp_audio_ipi_send(int task_scene, int data_type, int ack_type,
		     uint16_t msg_id, uint32_t param1, uint32_t param2,
		     char *payload)
{
	struct ipi_msg_t ipi_msg;
	int send_result = 0;

	memset((void *)&ipi_msg, 0, sizeof(struct ipi_msg_t));

	if (!is_audio_task_dsp_ready(task_scene)) {
		pr_info("%s(), is_scp_ready send false\n", __func__);
		return -1;
	}

	send_result = audio_send_ipi_msg(
		&ipi_msg, task_scene,
		AUDIO_IPI_LAYER_TO_DSP, data_type,
		ack_type, msg_id, param1, param2,
		(char *)payload);
	if (send_result)
		pr_info("%s(),scp_ipi send fail\n", __func__);

	return send_result;
}
EXPORT_SYMBOL(mtk_scp_audio_ipi_send);

/* get scene for ipi set/get buf API */
int mtk_get_ipi_buf_scene_rv(void)
{
	return READ_ONCE(rv_standby) ? -1 : TASK_SCENE_RV_SPK_PROCESS;
}
EXPORT_SYMBOL(mtk_get_ipi_buf_scene_rv);

int send_task_sharemem_to_scp(struct mtk_scp_audio_base *scp_audio, int daiid)
{
	struct scp_aud_task_base *task_base;
	struct audio_dsp_dram msg = {};
	int ret, scene;

	if (!scp_audio || daiid < 0 || daiid >= SCP_AUD_TASK_DAI_NUM)
		return -EINVAL;
	task_base = &scp_audio->task_base[daiid];
	scene = get_scene_by_daiid(daiid);
	/* Retain the 32-byte firmware layout. AP virtual addresses have no
	 * meaning on RV; only the bus address and byte count are shared.
	 */
	static_assert(sizeof(msg) == MAX_PAYLOAD_SIZE);
	msg.phy_addr = task_base->msg_atod_share_buf.phy_addr;
	msg.size = task_base->msg_atod_share_buf.size;
	ret = mtk_scp_audio_ipi_send(scene, AUDIO_IPI_PAYLOAD, AUDIO_IPI_MSG_BYPASS_ACK,
				     AUDIO_DSP_TASK_MSGA2DSHAREMEM, sizeof(msg), 0, (char *)&msg);
	if (ret)
		return ret;
	msg.phy_addr = task_base->msg_dtoa_share_buf.phy_addr;
	msg.size = task_base->msg_dtoa_share_buf.size;
	return mtk_scp_audio_ipi_send(scene, AUDIO_IPI_PAYLOAD, AUDIO_IPI_MSG_BYPASS_ACK,
				      AUDIO_DSP_TASK_MSGD2ASHAREMEM, sizeof(msg), 0, (char *)&msg);
}

int get_audio_mem_type(struct snd_pcm_substream *substream)
{
	if (substream->runtime->dma_addr < 0x20000000)
		return MEMORY_SRAM;
	else
		return MEMORY_DRAM;
}

int scp_audio_get_pcmdir(int dir, struct audio_hw_buffer buf)
{
	int ret = -1;
	struct mtk_scp_audio_base *scp_audio = get_scp_audio_base();

	if (dir == SNDRV_PCM_STREAM_CAPTURE)
		ret = SCP_AUDIO_TASK_PCM_HWPARAM_UL;
	else if (dir == SNDRV_PCM_STREAM_PLAYBACK)
		ret = SCP_AUDIO_TASK_PCM_HWPARAM_DL;

	if (scp_audio->ref_memif == buf.audio_memiftype)
		ret = SCP_AUDIO_TASK_PCM_HWPARAM_REF;

	return ret;
}

static int set_aud_buf_attr(struct audio_hw_buffer *audio_hwbuf,
			    struct snd_pcm_substream *substream,
			    struct snd_pcm_hw_params *params,
			    int irq_usage,
			    struct snd_soc_dai *dai)
{
	int ret = 0;

	if (audio_hwbuf == NULL) {
		pr_info("%s audio_hwbuf == NULL", __func__);
		return -1;
	}

	ret = set_afe_audio_pcmbuf(audio_hwbuf, substream);
	if (ret < 0) {
		pr_info("set_afe_audio_pcmbuf fail\n");
		return -1;
	}

	audio_hwbuf->hw_buffer = SCP_BUFFER_HW_MEM; //TODO BUFFER_TYPE_HW_MEM;
	audio_hwbuf->irq_num = irq_usage;
	audio_hwbuf->audio_memiftype = dai->id;
	audio_hwbuf->memory_type = get_audio_mem_type(substream);

	ret = set_audiobuffer_threshold(audio_hwbuf, substream);
	if (ret < 0) {
		pr_info("set_audiobuffer_threshold fail\n");
		return -1;
	}

	ret = set_audiobuffer_attribute(
		audio_hwbuf,
		substream, params,
		scp_audio_get_pcmdir(substream->stream, *audio_hwbuf));
	if (ret < 0) {
		pr_info("set_audiobuffer_attribute fail\n");
		return -1;
	}

	pr_info("%s() memiftype: %d ch: %u fmt: %u rate: %u dir: %d, start_thres: %u stop_thres: %u period_size: %d period_cnt: %d\n",
		__func__,
		audio_hwbuf->audio_memiftype,
		audio_hwbuf->aud_buffer.buffer_attr.channel,
		audio_hwbuf->aud_buffer.buffer_attr.format,
		audio_hwbuf->aud_buffer.buffer_attr.rate,
		audio_hwbuf->aud_buffer.buffer_attr.direction,
		audio_hwbuf->aud_buffer.start_threshold,
		audio_hwbuf->aud_buffer.stop_threshold,
		audio_hwbuf->aud_buffer.period_size,
		audio_hwbuf->aud_buffer.period_count);

	return 0;
}

/* function warp playback buffer information send to scp */
int afe_pcm_ipi_to_scp(int command, struct snd_pcm_substream *substream,
		       struct snd_pcm_hw_params *params,
		       struct snd_soc_dai *dai,
		       struct mtk_base_afe *afe)
{
	int ret = 0, daiid;
	struct audio_hw_buffer *audio_hwbuf;
	struct mtk_base_afe_memif *memif;
	struct scp_aud_task_base *task_base;
	const char *task_name;
	unsigned long vaddr;
	dma_addr_t paddr;

	if (!afe || !afe->memif || !dai || dai->id < 0 || dai->id >= afe->memif_size ||
	    !substream || !substream->runtime)
		return -EINVAL;
	guard(mutex)(&scp_audio_mem_lock);
	if (READ_ONCE(rv_standby))
		return -ENODEV;
	memif = &afe->memif[dai->id];
	daiid = scp_dai_by_memif(dai->id);
	if (daiid < 0 || daiid >= SCP_AUD_TASK_DAI_NUM)
		return -1;
	task_name = get_taskname_by_daiid(daiid);
	task_base = get_taskbase_by_daiid(daiid);

	pr_info("%s(), %s send cmd 0x%x\n", __func__, task_name, command);

	if (!task_base || !task_base->msg_atod_share_buf.phy_addr ||
	    !task_base->msg_atod_share_buf.va_addr) {
		pr_warn("%s msg_atod_share_buf error!\n", __func__);
		return -1;
	}

	vaddr = task_base->msg_atod_share_buf.va_addr;
	paddr = task_base->msg_atod_share_buf.phy_addr;
	audio_hwbuf = (struct audio_hw_buffer *)vaddr;

	/* send msg by task by unsing common function */
	switch (command) {
	case AUDIO_DSP_TASK_PCM_HWPARAM:
	case AUDIO_DSP_TASK_PCM_PREPARE:
		/* send to task with hw_param information, buffer and pcm attribute
		 * or send to task with prepare status
		 */

		ret = set_aud_buf_attr(audio_hwbuf, substream, params, memif->irq_usage, dai);
		if (ret < 0)
			return ret;
		ret = mtk_scp_audio_ipi_send(get_scene_by_daiid(daiid),
				       AUDIO_IPI_PAYLOAD,
				       AUDIO_IPI_MSG_NEED_ACK,
				       command,
				       sizeof(task_base->msg_atod_share_buf.phy_addr),
				       0,
				       (char *)
				       &paddr);
		break;
	case AUDIO_DSP_TASK_PCM_HWFREE:
		ret = set_aud_buf_attr(audio_hwbuf, substream, params, memif->irq_usage, dai);
		if (ret < 0)
			return ret;
		/* send to task with prepare status */
		ret = mtk_scp_audio_ipi_send(get_scene_by_daiid(daiid),
				       AUDIO_IPI_MSG_ONLY,
				       AUDIO_IPI_MSG_NEED_ACK,
				       AUDIO_DSP_TASK_PCM_HWFREE,
				       scp_audio_get_pcmdir(substream->stream,
				       *audio_hwbuf),
				       0,
				       NULL);
		break;
	default:
		pr_warn("%s error command: %d\n", __func__, command);
		return -1;
	}
	return ret;
}
EXPORT_SYMBOL_GPL(afe_pcm_ipi_to_scp);

static struct mtk_base_afe_memif *scp_memif(int id)
{
	lockdep_assert_held(&scp_audio_mem_lock);
	if (!audio_afe || !audio_afe->memif || id < 0 || id >= audio_afe->memif_size)
		return NULL;
	return &audio_afe->memif[id];
}

static void mtk_reset_memif_sharemem(int id)
{
	struct mtk_base_afe_memif *memif = scp_memif(id);

	if (memif)
		memif->use_scp_share_mem = 0;
}

void mtk_reset_scp_audio_sharemem(void)
{
	struct mtk_scp_audio_base *scp_audio;

	guard(mutex)(&scp_audio_mem_lock);
	scp_audio = get_scp_audio_base();
	if (scp_audio == NULL)
		return;
	mtk_reset_memif_sharemem(scp_audio->dl_memif);
	mtk_reset_memif_sharemem(scp_audio->ul_memif);
	mtk_reset_memif_sharemem(scp_audio->ref_memif);
}

static int mtk_reinit_scp_audio(void)
{
	int ret = 0, scene = 0, daiid = 0;

	for (daiid = 0; daiid < SCP_AUD_TASK_DAI_NUM; daiid++) {
		ret = send_task_sharemem_to_scp(get_scp_audio_base(), daiid);
		if (ret)
			return ret;
		scene = get_scene_by_daiid(daiid);
		ret = mtk_scp_audio_ipi_send(scene, AUDIO_IPI_MSG_ONLY,
					     AUDIO_IPI_MSG_BYPASS_ACK,
					     AUDIO_DSP_TASK_RESET,
					     0, 0, NULL);
		if (ret)
			return ret;
	}
	return ret;
}

int scp_audio_pcm_recover_event(struct notifier_block *this,
				  unsigned long event,
				  void *ptr)
{
	switch (event) {
	case SCP_EVENT_READY: {
		pr_info("%s(), SCP_EVENT_READY\n", __func__);
		WRITE_ONCE(rv_standby, !!mtk_reinit_scp_audio());
		break;
	}
	case SCP_EVENT_STOP:
		WRITE_ONCE(rv_standby, true);
		mtk_reset_scp_audio_sharemem(); //Release memif ctrl back to AP
		pr_info("%s(), SCP_EVENT_STOP\n", __func__);
		break;
	}
	return NOTIFY_DONE;
}

void init_scp_spk_process_enable(int enable_flag)
{
	pr_info("%s enable_flag: %d\n", __func__, enable_flag);
	mscpSpkProcessEnable = enable_flag;
}

static int scp_spk_process_enable_set(struct snd_kcontrol *kcontrol,
					    struct snd_ctl_elem_value *ucontrol)
{
	pr_info("%s enable_flag: %d\n", __func__, mscpSpkProcessEnable);
	mscpSpkProcessEnable = ucontrol->value.integer.value[0];

	return 0;
}

static int scp_spk_process_enable_get(struct snd_kcontrol *kcontrol,
					    struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = mscpSpkProcessEnable;

	return 0;
}

static int is_scp_ready_get(struct snd_kcontrol *kcontrol,
			    struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = is_scp_audio_ready();
	return 0;
}

enum scp_audio_route { ROUTE_DL, ROUTE_UL, ROUTE_IV };

static int scp_sharemem_control(struct snd_kcontrol *kcontrol,
				struct snd_ctl_elem_value *ucontrol, bool set)
{
	struct soc_mixer_control *ctl = (void *)kcontrol->private_value;
	struct mtk_scp_audio_base *audio;
	struct mtk_base_afe_memif *memif;
	long level;

	guard(mutex)(&scp_audio_mem_lock);
	audio = get_scp_audio_base();
	if (!audio)
		return -ENODEV;
	switch (ctl->shift) {
	case ROUTE_DL:
		memif = scp_memif(audio->dl_memif);
		break;
	case ROUTE_UL:
		memif = scp_memif(audio->ul_memif);
		break;
	case ROUTE_IV:
		memif = scp_memif(audio->ref_memif);
		break;
	default:
		return -EINVAL;
	}
	if (!memif)
		return -ENODEV;
	if (!set) {
		ucontrol->value.integer.value[0] = memif->use_scp_share_mem;
		return 0;
	}
	level = ucontrol->value.integer.value[0];
	if (level != 0 && level != 1)
		return -EINVAL;
	if (level && READ_ONCE(rv_standby))
		return -EAGAIN;
	if (memif->use_scp_share_mem == level)
		return 0;
	memif->use_scp_share_mem = level;
	return 1;
}

static int scp_sharemem_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	return scp_sharemem_control(kcontrol, ucontrol, false);
}

static int scp_sharemem_set(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	return scp_sharemem_control(kcontrol, ucontrol, true);
}

static const struct snd_kcontrol_new scp_audio_platform_kcontrols[] = {
	SOC_SINGLE_EXT("scp_spk_process_enable", SND_SOC_NOPM, 0, 0xffff, 0,
		       scp_spk_process_enable_get,
		       scp_spk_process_enable_set),
	SOC_SINGLE_EXT("is_scp_ready", SND_SOC_NOPM, 0, 0xffff, 0,
		       is_scp_ready_get, NULL),
	SOC_SINGLE_EXT("mtk_scp_spk_dl_scenario", SND_SOC_NOPM, ROUTE_DL, 1, 0,
		       scp_sharemem_get, scp_sharemem_set),
	SOC_SINGLE_EXT("mtk_scp_spk_ul_scenario", SND_SOC_NOPM, ROUTE_UL, 1, 0,
		       scp_sharemem_get, scp_sharemem_set),
	SOC_SINGLE_EXT("mtk_scp_spk_iv_scenario", SND_SOC_NOPM, ROUTE_IV, 1, 0,
		       scp_sharemem_get, scp_sharemem_set),
};

/* Both the direct mailbox interrupt and the queued IPI can reference the
 * current PCM stream. Stop new readers and wait before releasing its ring.
 */
static void scp_pcm_quiesce(void)
{
	/* Pair with the acquire in both RX paths before waiting for readers. */
	smp_store_release(&pcm_active, false);
	synchronize_srcu(&scp_pcm_readers);
}

static void scp_pcm_release(struct mtk_scp_audio_base *audio,
			    struct scp_aud_task_base *task, struct snd_pcm_substream *stream)
{
	if (!task->ring_share_buf.va_addr)
		return;
	scp_audio_free_sharemem_ring(task, audio->genpool);
	release_snd_dmabuffer(&stream->dma_buffer);
	audio->release_dram_resource(audio->dev);
}

static int mtk_scp_audio_pcm_open(struct snd_soc_component *component,
		struct snd_pcm_substream *substream)
{
	int ret = 0;
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct snd_pcm_runtime *runtime = substream->runtime;
	struct mtk_scp_audio_base *scp_aud = snd_soc_component_get_drvdata(component);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	int id = cpu_dai->id;
	struct scp_aud_task_base *task_base = get_taskbase_by_daiid(id);
	int feature_id = get_feature_by_daiid(id);
	const char *task_name = get_taskname_by_daiid(id);

	pr_info("%s(), %s\n", __func__, task_name);

	if (!scp_aud || !task_base) {
		pr_info("%s(), NULL! %p,%p\n", __func__, scp_aud, task_base);
		return -1;
	}

	if (READ_ONCE(rv_standby))
		return -EAGAIN;
	if (task_base->substream)
		return -EBUSY;
	memcpy((void *)(&(runtime->hw)), (void *)scp_aud->scp_audio_hardware,
	       sizeof(struct snd_pcm_hardware));
	runtime->hw.buffer_bytes_max = min_t(size_t, runtime->hw.buffer_bytes_max,
					     gen_pool_avail(scp_aud->genpool));

	scp_register_feature(feature_id);
	/* send to task with open information */
	ret = mtk_scp_audio_ipi_send(get_scene_by_daiid(id),
				     AUDIO_IPI_MSG_ONLY,
				     AUDIO_IPI_MSG_NEED_ACK,
				     AUDIO_DSP_TASK_OPEN,
				     0, 0, NULL);
	if (ret < 0) {
		pr_info("%s() ret[%d]\n", __func__, ret);
		scp_deregister_feature(feature_id);
		goto error;
	}

	/* set the wait_for_avail to 2 sec*/
	substream->wait_time = msecs_to_jiffies(2 * 1000);

	task_base->substream = substream;
	task_base->underflowed = 0;

error:
	return ret;
}

static int mtk_scp_audio_pcm_close(struct snd_soc_component *component,
		struct snd_pcm_substream *substream)
{
	int ret = 0;
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	int id = cpu_dai->id;
	struct scp_aud_task_base *task_base = get_taskbase_by_daiid(id);
	int feature_id = get_feature_by_daiid(id);
	const char *task_name = get_taskname_by_daiid(id);

	pr_info("%s(), %s\n", __func__, task_name);

	if (!task_base) {
		pr_info("%s(), task base NULL!\n", __func__);
		return -1;
	}

	if (task_base->substream != substream)
		return -EINVAL;
	scp_pcm_quiesce();
	/* send to task with close information */
	ret = mtk_scp_audio_ipi_send(get_scene_by_daiid(id),
				     AUDIO_IPI_MSG_ONLY,
				     AUDIO_IPI_MSG_NEED_ACK,
				     AUDIO_DSP_TASK_CLOSE, 0, 0, NULL);
	if (ret)
		pr_info("%s ret[%d]\n", __func__, ret);

	scp_deregister_feature(feature_id);

	scp_pcm_release(snd_soc_component_get_drvdata(component), task_base, substream);
	task_base->substream = NULL;

	return ret;
}

static int mtk_scp_audio_pcm_hw_params(struct snd_soc_component *component,
		struct snd_pcm_substream *substream,
		struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct mtk_scp_audio_base *scp_audio = snd_soc_component_get_drvdata(component);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	int id = cpu_dai->id;
	struct scp_aud_task_base *task_base = get_taskbase_by_daiid(id);
	void *ipi_audio_buf; /* dsp <-> audio data struct*/
	int ret = 0;
	const char *task_name = get_taskname_by_daiid(id);

	pr_info("%s(), %s\n", __func__, task_name);
	if (!scp_audio || !task_base) {
		pr_info("%s(), NULL! %p,%p\n", __func__, scp_audio, task_base);
		return -1;
	}

	if (task_base->substream != substream || READ_ONCE(rv_standby))
		return -EAGAIN;
	scp_pcm_quiesce();
	scp_pcm_release(scp_audio, task_base, substream);
	reset_audiobuffer_hw(&task_base->share_hw_buf);
	reset_audiobuffer_hw(&task_base->temp_work_buf);
	ret = scp_audio_allocate_sharemem_ring(task_base,
					       params_buffer_bytes(params),
					       scp_audio->genpool);
	if (ret < 0)
		return ret;
	scp_audio->request_dram_resource(scp_audio->dev);

#ifdef DEBUG_VERBOSE
	//dump_audio_dram(&task_base->msg_atod_share_buf);
	//dump_audio_dram(&task_base->msg_dtoa_share_buf);
	//dump_audio_dram(&task_base->ring_share_buf);
#endif
	ret = dram_to_snd_dmabuffer(&task_base->ring_share_buf,
					&substream->dma_buffer);
	if (ret < 0)
		goto error;
	ret = set_audiobuffer_hw(&task_base->share_hw_buf,
				 SCP_BUFFER_SHARE_MEM);
	if (ret < 0)
		goto error;
	ret = set_audiobuffer_memorytype(&task_base->share_hw_buf,
					 MEMORY_DRAM);
	if (ret < 0)
		goto error;
	ret = set_audiobuffer_attribute(&task_base->share_hw_buf,
					substream,
					params,
					scp_audio_get_pcmdir(substream->stream,
					task_base->share_hw_buf));
	if (ret < 0)
		goto error;

	memcpy(&task_base->temp_work_buf, &task_base->share_hw_buf,
	       sizeof(struct audio_hw_buffer));
	/* send audio_hw_buffer to SCP side */
	ipi_audio_buf = (void *)task_base->msg_atod_share_buf.va_addr;
	memcpy((void *)ipi_audio_buf, (void *)&task_base->share_hw_buf,
	       sizeof(struct audio_hw_buffer));

#ifdef DEBUG_VERBOSE
	dump_rbuf_s(__func__, &task_base->ring_buf);
#endif

	/* send to task with hw_param information , buffer and pcm attribute */
	ret = mtk_scp_audio_ipi_send(get_scene_by_daiid(id), AUDIO_IPI_PAYLOAD,
				     AUDIO_IPI_MSG_NEED_ACK, AUDIO_DSP_TASK_HWPARAM,
				     sizeof(task_base->msg_atod_share_buf.phy_addr), 0,
				     (char *)&task_base->msg_atod_share_buf.phy_addr);
	if (!ret)
		return 0;
error:
	scp_pcm_release(scp_audio, task_base, substream);
	return ret;
}

static int mtk_scp_audio_pcm_hw_free(struct snd_soc_component *component,
		struct snd_pcm_substream *substream)
{
	int ret = 0;
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct mtk_scp_audio_base *scp_audio = snd_soc_component_get_drvdata(component);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	int id = cpu_dai->id;
	struct scp_aud_task_base *task_base = get_taskbase_by_daiid(id);
	const char *task_name = get_taskname_by_daiid(id);

	pr_info("%s(), %s\n", __func__, task_name);
	if (!scp_audio || !task_base) {
		pr_info("%s(), NULL! %p,%p\n", __func__, scp_audio, task_base);
		return -1;
	}

	if (!task_base->ring_share_buf.va_addr)
		return 0;
	scp_pcm_quiesce();
	/* send to task with free status */
	ret = mtk_scp_audio_ipi_send(get_scene_by_daiid(id),
				     AUDIO_IPI_MSG_ONLY,
				     AUDIO_IPI_MSG_NEED_ACK,
				     AUDIO_DSP_TASK_HWFREE, 1, 0, NULL);

	if (ret)
		pr_info("%s ret[%d]\n", __func__, ret);


	scp_pcm_release(scp_audio, task_base, substream);
	reset_audiobuffer_hw(&task_base->share_hw_buf);

	return ret;
}

static int mtk_scp_audio_pcm_hw_prepare(struct snd_soc_component *component,
		struct snd_pcm_substream *substream)
{
	int ret = 0;
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	int id = cpu_dai->id;
	struct scp_aud_task_base *task_base = get_taskbase_by_daiid(id);
	void *ipi_audio_buf; /* dsp <-> audio data struct */
	struct audio_hw_buffer *hw_buf;
	const char *task_name = get_taskname_by_daiid(id);

	pr_info("%s(), %s\n", __func__, task_name);
	if (!task_base) {
		pr_info("%s(), task base NULL!\n", __func__);
		return -1;
	}

	if (!task_base->ring_share_buf.va_addr || READ_ONCE(rv_standby))
		return -EAGAIN;
	scp_pcm_quiesce();
	hw_buf = &task_base->share_hw_buf;
	/* The data type of stop_threshold in userspace is unsigned int.
	 * However its data type in kernel space is unsigned long.
	 * It needs to convert to ULONG_MAX in kernel space
	 */
	if (substream->runtime->stop_threshold == ~(0U))
		substream->runtime->stop_threshold = ULONG_MAX;

	clear_audiobuffer_hw(hw_buf);
	RingBuf_Reset(&task_base->ring_buf);
	RingBuf_Bridge_Reset(&hw_buf->aud_buffer.buf_bridge);
	RingBuf_Bridge_Reset(
		&task_base->temp_work_buf.aud_buffer.buf_bridge);

	ret = set_audiobuffer_threshold(hw_buf, substream);
	if (ret < 0)
		pr_warn("%s set_audiobuffer_attribute err\n", __func__);

	pr_info("%s(), %s start_threshold: %u stop_threshold: %u period_size: %d period_count: %d\n",
		__func__, task_name,
		hw_buf->aud_buffer.start_threshold,
		hw_buf->aud_buffer.stop_threshold,
		hw_buf->aud_buffer.period_size,
		hw_buf->aud_buffer.period_count);

	/* send audio_hw_buffer to SCP side */
	ipi_audio_buf = (void *)task_base->msg_atod_share_buf.va_addr;
	memcpy((void *)ipi_audio_buf, (void *)hw_buf,
	       sizeof(struct audio_hw_buffer));

	/* send to task with prepare status */
	ret = mtk_scp_audio_ipi_send(get_scene_by_daiid(id), AUDIO_IPI_PAYLOAD,
				     AUDIO_IPI_MSG_NEED_ACK, AUDIO_DSP_TASK_PREPARE,
				     sizeof(task_base->msg_atod_share_buf.phy_addr), 0,
				     (char *)&task_base->msg_atod_share_buf.phy_addr);
	if (!ret) {
		/* Publish the prepared stream and ring before accepting periods. */
		smp_store_release(&pcm_active, true);
	}
	return ret;
}

static int mtk_scp_audio_start(struct snd_pcm_substream *substream,
			 struct mtk_scp_audio_base *scp_audio)
{
	int ret = 0;
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	int id = cpu_dai->id;
	struct scp_aud_task_base *task_base = get_taskbase_by_daiid(id);
	const char *task_name = get_taskname_by_daiid(id);

	pr_info("%s(), %s\n", __func__, task_name);
	if (!task_base) {
		pr_info("%s(), task base NULL!\n", __func__);
		return -1;
	}

	task_base->underflowed = 0;

	ret = mtk_scp_audio_ipi_send(get_scene_by_daiid(id),
				     AUDIO_IPI_MSG_ONLY,
				     AUDIO_IPI_MSG_DIRECT_SEND,
				     AUDIO_DSP_TASK_START,
				     1, 0, NULL);
	return ret;
}

static int mtk_scp_audio_stop(struct snd_pcm_substream *substream,
			struct mtk_scp_audio_base *scp_audio)
{
	int ret = 0;
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	int id = cpu_dai->id;

	/* Avoid print log in alsa stop. If underflow happens,
	 * log will be printed in ISR.
	 */
	const char *task_name = get_taskname_by_daiid(id);

	pr_info("%s(), %s\n", __func__, task_name);

	ret = mtk_scp_audio_ipi_send(get_scene_by_daiid(id),
				     AUDIO_IPI_MSG_ONLY,
				     AUDIO_IPI_MSG_DIRECT_SEND,
				     AUDIO_DSP_TASK_STOP,
				     1, 0, NULL);

	return ret;
}

static int mtk_scp_audio_pcm_hw_trigger(struct snd_soc_component *component,
		struct snd_pcm_substream *substream, int cmd)
{
	struct mtk_scp_audio_base *scp_audio = snd_soc_component_get_drvdata(component);

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
		return mtk_scp_audio_start(substream, scp_audio);
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
		return mtk_scp_audio_stop(substream, scp_audio);
	}
	return -EINVAL;
}

static int mtk_scp_audio_pcm_copy_dl(struct snd_pcm_substream *substream,
			       int copy_size,
			       struct scp_aud_task_base *task_base,
			       struct iov_iter *buf)
{
	int ret = 0, availsize = 0;
	int ack_type;
	void *ipi_audio_buf; /* dsp <-> audio data struct */
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	int id = cpu_dai->id;
	struct RingBuf *ringbuf = &task_base->ring_buf;
	struct ringbuf_bridge *buf_bridge =
		&(task_base->share_hw_buf.aud_buffer.buf_bridge);
	unsigned long flags = 0;
	spinlock_t *ringbuf_lock = &task_base->ringbuf_lock;
	const char *task_name = get_taskname_by_daiid(id);

#ifdef DEBUG_VERBOSE
	dump_rbuf_s(__func__, &task_base->ring_buf);
	dump_rbuf_bridge_s(__func__,
			   &task_base->share_hw_buf.aud_buffer.buf_bridge);
#endif

	if (substream->runtime->status->state == SNDRV_PCM_STATE_XRUN) {
		pr_info_ratelimited("%s() %s state[%d]\n",
				    __func__, task_name,
				    substream->runtime->status->state);
		return -1;
	}

	Ringbuf_Check(ringbuf);
	Ringbuf_Bridge_Check(
		&task_base->share_hw_buf.aud_buffer.buf_bridge);

	spin_lock_irqsave(ringbuf_lock, flags);
	availsize = RingBuf_getFreeSpace(ringbuf);
	spin_unlock_irqrestore(ringbuf_lock, flags);
	if (availsize < copy_size) {
		pr_info("%s, id = %d, fail copy_size = %d availsize = %d\n",
			__func__, id, copy_size, RingBuf_getFreeSpace(ringbuf));
		dump_rbuf_s("check dlcopy", &task_base->ring_buf);
		dump_rbuf_bridge_s("check dlcopy",
			   &task_base->share_hw_buf.aud_buffer.buf_bridge);
		return -1;
	}

	ret = scp_audio_copy_iter(ringbuf->pBufBase, ringbuf->bufLen,
				 ringbuf->pWrite - ringbuf->pBufBase, buf,
				 copy_size, true);
	if (ret)
		return ret;
	spin_lock_irqsave(ringbuf_lock, flags);
	RingBuf_update_writeptr(ringbuf, copy_size);
	RingBuf_Bridge_update_writeptr(buf_bridge, copy_size);
	spin_unlock_irqrestore(ringbuf_lock, flags);

	/* send audio_hw_buffer to SCP side*/
	ipi_audio_buf = (void *)task_base->msg_atod_share_buf.va_addr;
	memcpy((void *)ipi_audio_buf, (void *)&task_base->share_hw_buf,
	       sizeof(struct audio_hw_buffer));

	if (substream->runtime->status->state != SNDRV_PCM_STATE_RUNNING)
		ack_type = AUDIO_IPI_MSG_NEED_ACK;
	else
		ack_type = AUDIO_IPI_MSG_BYPASS_ACK;
	ret = mtk_scp_audio_ipi_send(get_scene_by_daiid(id), AUDIO_IPI_PAYLOAD,
			ack_type, AUDIO_DSP_TASK_DLCOPY,
			sizeof(task_base->msg_atod_share_buf.phy_addr),
			0,
			(char *)&task_base->msg_atod_share_buf.phy_addr);

#ifdef DEBUG_VERBOSE
	dump_rbuf_s(__func__, ringbuf);
#endif

	return ret;
}

static int mtk_scp_audio_pcm_copy_ul(struct snd_pcm_substream *substream,
			       int copy_size,
			       struct scp_aud_task_base *task_base,
			       struct iov_iter *buf)
{
	int ret = 0, availsize = 0;
	void *ipi_audio_buf; /* dsp <-> audio data struct */
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	int id = cpu_dai->id;
	struct RingBuf *ringbuf = &(task_base->ring_buf);
	unsigned long flags = 0;
	spinlock_t *ringbuf_lock = &task_base->ringbuf_lock;

#ifdef DEBUG_VERBOSE
	dump_rbuf_s(__func__, &task_base->ring_buf);
	dump_rbuf_bridge_s(__func__,
			   &task_base->share_hw_buf.aud_buffer.buf_bridge);
#endif
	Ringbuf_Check(&task_base->ring_buf);
	Ringbuf_Bridge_Check(
			&task_base->share_hw_buf.aud_buffer.buf_bridge);

	spin_lock_irqsave(ringbuf_lock, flags);
	availsize = RingBuf_getDataCount(ringbuf);
	spin_unlock_irqrestore(ringbuf_lock, flags);

	if (availsize < copy_size) {
		pr_info("%s fail copy_size = %d availsize = %d\n", __func__,
			copy_size, RingBuf_getFreeSpace(ringbuf));
		return -1;
	}

	/* get audio_buffer from ring buffer */
	ret = scp_audio_copy_iter(ringbuf->pBufBase, ringbuf->bufLen,
				 ringbuf->pRead - ringbuf->pBufBase, buf,
				 copy_size, false);
	if (ret)
		return ret;
	spin_lock_irqsave(ringbuf_lock, flags);
	RingBuf_update_readptr(ringbuf, copy_size);
	sync_bridge_ringbuf_readidx(&task_base->share_hw_buf.aud_buffer.buf_bridge,
				    &task_base->ring_buf);
	spin_unlock_irqrestore(ringbuf_lock, flags);

	ipi_audio_buf = (void *)task_base->msg_atod_share_buf.va_addr;
	memcpy((void *)ipi_audio_buf, (void *)&task_base->share_hw_buf,
		sizeof(struct audio_hw_buffer));
	ret = mtk_scp_audio_ipi_send(get_scene_by_daiid(id), AUDIO_IPI_PAYLOAD,
			AUDIO_IPI_MSG_NEED_ACK, AUDIO_DSP_TASK_ULCOPY,
			sizeof(task_base->msg_atod_share_buf.phy_addr),
			0,
			(char *)&task_base->msg_atod_share_buf.phy_addr);

#ifdef DEBUG_VERBOSE
	dump_rbuf_bridge_s("1 mtk_scp_audio_ul_handler",
				&task_base->share_hw_buf.aud_buffer.buf_bridge);
	dump_rbuf_s("1 mtk_scp_audio_ul_handler",
				&task_base->ring_buf);
#endif
	return ret;
}

static int mtk_scp_audio_pcm_copy(struct snd_soc_component *component,
		struct snd_pcm_substream *substream, int channel,
		snd_pcm_uframes_t pos, struct iov_iter *buf,
		unsigned long bytes)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	int id = cpu_dai->id;
	struct scp_aud_task_base *task_base = get_taskbase_by_daiid(id);
	int ret = 0;

	if (!task_base) {
		pr_info("%s(), task base NULL!\n", __func__);
		return -1;
	}

	if (!bytes || bytes > INT_MAX) {
		pr_info(
			"error %s channel = %d pos = %lu count = %lu bytes = %lu\n",
			__func__, channel, pos, bytes, bytes);
		return -1;
	}

	if (is_audio_task_dsp_ready(TASK_SCENE_RV_SPK_PROCESS) == false) { //TODO not fix
		pr_info("%s(), scp not ready", __func__);
		return -1;
	}

	if (substream->stream == SNDRV_PCM_STREAM_PLAYBACK)
		ret = mtk_scp_audio_pcm_copy_dl(substream, bytes, task_base, buf);
	else
		ret = mtk_scp_audio_pcm_copy_ul(substream, bytes, task_base, buf);

	return ret;
}

static bool mtk_scp_aud_check_exception(struct mtk_scp_audio_base *scp_aud,
				    struct ipi_msg_t *ipi_msg, int id)
{
	struct scp_aud_task_base *task_base = get_taskbase_by_daiid(id);
	const char *task_name = get_taskname_by_daiid(id);

	if (!task_base) {
		pr_info("%s(), task base NULL!\n", __func__);
		return -1;
	}

	if (!task_base->substream) {
		pr_info_ratelimited("%s() %s substream NULL\n",
				    __func__, task_name);
		return false;
	}

	if (!snd_pcm_running(task_base->substream)) {
		pr_info_ratelimited("%s() %s state[%d]\n",
			__func__, task_name,
			task_base->substream->runtime->status->state);
		return false;
	}

	/* reset message */
	if (ipi_msg && ipi_msg->param2 == SCP_DL_CONSUME_RESET) {
		unsigned long flags;

		pr_info("%s() %s scp audio reset\n", __func__, task_name);
		spin_lock_irqsave(&task_base->ringbuf_lock, flags);
		RingBuf_Reset(&task_base->ring_buf);
		RingBuf_Bridge_Reset(&task_base->share_hw_buf.aud_buffer.buf_bridge);
		spin_unlock_irqrestore(&task_base->ringbuf_lock, flags);
		snd_pcm_period_elapsed(task_base->substream);
		return true;
	}

	/* underflow message */
	if (ipi_msg && ipi_msg->param2 == SCP_DL_CONSUME_UNDERFLOW) {
		pr_info("%s() %s scp audio underflow\n", __func__, task_name);
		task_base->underflowed = true;

		snd_pcm_period_elapsed(task_base->substream);

		return true;
	}
	return false;

}

static void scp_pcm_consume(struct scp_aud_task_base *task, u64 read)
{
	struct snd_pcm_substream *stream = task->substream;
	struct ringbuf_bridge *bridge = &task->share_hw_buf.aud_buffer.buf_bridge;
	struct RingBuf *ring = &task->ring_buf;
	unsigned long flags;
	u64 delta;

	if (!stream || stream->stream != SNDRV_PCM_STREAM_PLAYBACK || !snd_pcm_running(stream))
		return;
	spin_lock_irqsave(&task->ringbuf_lock, flags);
	if (!bridge->bufLen || read < bridge->pBufBase || read > bridge->pBufEnd)
		goto invalid;
	delta = read >= bridge->pRead ? read - bridge->pRead :
		bridge->bufLen - (bridge->pRead - read);
	if (!delta || delta > ring->datacount)
		goto invalid;
	RingBuf_update_readptr(ring, delta);
	bridge->pRead = read == bridge->pBufEnd ? bridge->pBufBase : read;
	bridge->datacount = ring->datacount;
	spin_unlock_irqrestore(&task->ringbuf_lock, flags);
	snd_pcm_period_elapsed(stream);
	return;
invalid:
	spin_unlock_irqrestore(&task->ringbuf_lock, flags);
}

static void mtk_scp_aud_dl_handler(struct mtk_scp_audio_base *scp_aud,
			       struct ipi_msg_t *ipi_msg, int id)
{
	struct scp_aud_task_base *task_base = get_taskbase_by_daiid(id);

	if (!task_base) {
		pr_info("%s(), task base NULL!\n", __func__);
		return;
	}

	if (task_base->substream == NULL) {
		pr_info("%s = substream == NULL\n", __func__);
		goto SCP_IRQ_HANDLER_ERR;
	}

	if (!snd_pcm_running(task_base->substream)) {
		pr_info("%s = state[%d]\n", __func__,
			 task_base->substream->runtime->status->state);
		goto SCP_IRQ_HANDLER_ERR;
	}

	/* notify subsream */
	snd_pcm_period_elapsed(task_base->substream);
SCP_IRQ_HANDLER_ERR:
	return;
}

static void mtk_scp_aud_ul_handler(struct mtk_scp_audio_base *scp_aud,
			       struct ipi_msg_t *ipi_msg, int id)
{
	struct scp_aud_task_base *task_base = get_taskbase_by_daiid(id);
	void *ipi_audio_buf;
	unsigned long flags;
	spinlock_t *ringbuf_lock = &task_base->ringbuf_lock;

	if (!task_base) {
		pr_info("%s(), task base NULL!\n", __func__);
		return;
	}

	if (!task_base->substream || task_base->substream->stream != SNDRV_PCM_STREAM_CAPTURE) {
		pr_info("%s substream NULL\n", __func__);
		return;
	}


	if (!snd_pcm_running(task_base->substream)) {
		pr_info("%s = state[%d]\n", __func__,
			 task_base->substream->runtime->status->state);
		goto SCP_IRQ_HANDLER_ERR;
	}

	if (task_base->substream->runtime->status->state
	    != SNDRV_PCM_STATE_RUNNING) {
		pr_info("%s = state[%d]\n", __func__,
			 task_base->substream->runtime->status->state);
		goto SCP_IRQ_HANDLER_ERR;
	}

	if (ipi_msg && ipi_msg->param2 == SCP_UL_READ_RESET) {
		spin_lock_irqsave(ringbuf_lock, flags);
		RingBuf_Reset(&task_base->ring_buf);
		/* set buf size full to trigger pcm_read */
		task_base->ring_buf.datacount = task_base->ring_buf.bufLen;
		spin_unlock_irqrestore(ringbuf_lock, flags);
		pr_info("%s reset UL\n", __func__);
		snd_pcm_period_elapsed(task_base->substream);
		goto SCP_IRQ_HANDLER_ERR;
	}

	/* upadte for write index*/
	ipi_audio_buf = (void *)task_base->msg_dtoa_share_buf.va_addr;

	memcpy((void *)&task_base->temp_work_buf, (void *)ipi_audio_buf,
	       sizeof(struct audio_hw_buffer));

	task_base->share_hw_buf.aud_buffer.buf_bridge.pWrite =
		(task_base->temp_work_buf.aud_buffer.buf_bridge.pWrite);
#ifdef DEBUG_VERBOSE
	dump_rbuf_bridge_s(__func__,
			   &task_base->temp_work_buf.aud_buffer.buf_bridge);
	dump_rbuf_bridge_s(__func__,
			   &task_base->share_hw_buf.aud_buffer.buf_bridge);
#endif

	spin_lock_irqsave(ringbuf_lock, flags);
	sync_ringbuf_writeidx(&task_base->ring_buf,
			      &task_base->share_hw_buf.aud_buffer.buf_bridge);
	spin_unlock_irqrestore(ringbuf_lock, flags);

#ifdef DEBUG_VERBOSE
	dump_rbuf_s(__func__, &task_base->ring_buf);
#endif

	/* notify subsream */
	snd_pcm_period_elapsed(task_base->substream);
SCP_IRQ_HANDLER_ERR:
	return;
}

void scp_aud_ipi_handler(struct mtk_scp_audio_base *scp_aud,
		     struct ipi_msg_t *ipi_msg)

{
	int id = 0;

	if (!scp_aud) {
		pr_info("%s scp_aud NULL", __func__);
		return;
	}

	if (ipi_msg == NULL) {
		pr_info("%s ipi_msg == NULL\n", __func__);
		return;
	}

	id = get_daiid_by_scene(ipi_msg->task_scene);
	if (id < 0)
		return;

	if (!is_audio_task_dsp_ready(ipi_msg->task_scene)) {
		pr_info("%s(), is_scp_ready send false\n", __func__);
		return;
	}

	switch (ipi_msg->msg_id) {
	case AUDIO_DSP_TASK_IRQDL:
		mtk_scp_aud_dl_handler(scp_aud, ipi_msg, id);
		break;
	case AUDIO_DSP_TASK_IRQUL:
		mtk_scp_aud_ul_handler(scp_aud, ipi_msg, id);
		break;
	case AUDIO_DSP_TASK_DL_CONSUME_DATA: {
		struct audio_hw_buffer hw;

		/* check exceptions in consume message */
		if (mtk_scp_aud_check_exception(scp_aud, ipi_msg, id))
			break;
		if (ipi_msg->data_type != AUDIO_IPI_PAYLOAD || ipi_msg->payload_size != sizeof(hw))
			break;
		static_assert(sizeof(hw) <= sizeof(ipi_msg->payload));
		memcpy(&hw, ipi_msg->payload, sizeof(hw));
		scp_pcm_consume(&scp_aud->task_base[id], hw.aud_buffer.buf_bridge.pRead);
		break;
	}
	default:
		break;
	}
}

void scp_audio_pcm_ipi_recv(struct ipi_msg_t *ipi_msg)
{
	struct mtk_scp_audio_base *scp_aud = get_scp_audio_base();
	int idx;

	if (!scp_aud || !ipi_msg || ipi_msg->task_scene != TASK_SCENE_RV_SPK_PROCESS)
		return;
	idx = srcu_read_lock(&scp_pcm_readers);
	/* Match prepare and quiesce across the audio queue and the direct IRQ. */
	if (smp_load_acquire(&pcm_active) && !READ_ONCE(rv_standby))
		scp_aud->ipi_ops.ipi_handler(scp_aud, ipi_msg);
	srcu_read_unlock(&scp_pcm_readers, idx);
}

static snd_pcm_uframes_t mtk_scp_audio_pcm_pointer_ul
			 (struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	int id = cpu_dai->id;
	struct scp_aud_task_base *task_base = get_taskbase_by_daiid(id);
	int ptr_bytes;

#ifdef DEBUG_VERBOSE
	dump_rbuf_s(__func__, &task_base->ring_buf);
#endif

	ptr_bytes = task_base->ring_buf.pWrite - task_base->ring_buf.pBufBase;

	return bytes_to_frames(substream->runtime, ptr_bytes);
}

static snd_pcm_uframes_t mtk_scp_audio_pcm_pointer_dl
			 (struct snd_pcm_substream *substream)
{

	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	int id = cpu_dai->id;
	struct scp_aud_task_base *task_base = get_taskbase_by_daiid(id);
	int pcm_ptr_bytes, pcm_remap_ptr_bytes;
	spinlock_t *ringbuf_lock = &task_base->ringbuf_lock;
	unsigned long flags = 0;

#ifdef DEBUG_VERBOSE
	dump_rbuf_s("-mtk_scphw_pcm_pointer_dl", &task_base->ring_buf);
#endif

	/* handle for underflow */
	if (task_base->underflowed)
		return -1;

	spin_lock_irqsave(ringbuf_lock, flags);
	pcm_ptr_bytes = (int)(task_base->ring_buf.pRead -
			      task_base->ring_buf.pBufBase);
	spin_unlock_irqrestore(ringbuf_lock, flags);
	pcm_remap_ptr_bytes =
		bytes_to_frames(substream->runtime, pcm_ptr_bytes);

	return pcm_remap_ptr_bytes;
}

static snd_pcm_uframes_t mtk_scp_audiohw_pcm_pointer
			 (struct snd_soc_component *component,
			  struct snd_pcm_substream *substream)
{
	if (substream->stream == SNDRV_PCM_STREAM_PLAYBACK)
		return mtk_scp_audio_pcm_pointer_dl(substream);
	else
		return mtk_scp_audio_pcm_pointer_ul(substream);
}

static int scp_audio_mbox_recv_handler(unsigned int id, void *prdata, void *data, unsigned int len)
{
	struct mtk_scp_audio_base *audio = prdata;
	struct mbox_msg msg;
	int idx;

	if (id != IPI_IN_RV_SPK_PROCESS || !audio || !data || len < sizeof(msg))
		return -EINVAL;
	memcpy(&msg, data, sizeof(msg));
	/* The direct mailbox carries a full 32-bit scene, unlike the IPI header. */
	if (msg.scene_id != audio_scene_to_wire(TASK_SCENE_RV_SPK_PROCESS))
		return -EINVAL;
	idx = srcu_read_lock(&scp_pcm_readers);
	/* Pair with prepare before touching the ring in IRQ context. */
	if (smp_load_acquire(&pcm_active) && !READ_ONCE(rv_standby))
		scp_pcm_consume(&audio->task_base[SCP_AUD_TASK_SPK_PROCESS_ID], msg.pRead);
	srcu_read_unlock(&scp_pcm_readers, idx);
	return 0;
}

int scp_audio_attach(struct mtk_scp_audio_base *audio)
{
	struct mtk_mbox_device *boxes = scp_ipidev.mbdev;
	struct mtk_mbox_pin_recv *pin;
	void *buf;
	int ret, irq;

	static_assert(SCP_AUD_TASK_DAI_NUM == 1);
	static_assert(IPI_IN_RV_SPK_PROCESS < SCP_IPI_COUNT);
	if (!scp_ipidev.ipi_inited || !scp_ipidev.table || !boxes || !boxes->info_table)
		return -ENODEV;
	pin = scp_ipidev.table[IPI_IN_RV_SPK_PROCESS].pin_recv;
	if (!pin || pin->mbox >= boxes->count || pin->chan_id != IPI_IN_RV_SPK_PROCESS ||
	    pin->recv_opt != MBOX_RECV_MESSAGE || pin->cb_ctx_opt != MBOX_CB_IN_ISR ||
	    pin->msg_size < sizeof(struct mbox_msg) / MBOX_SLOT_SIZE)
		return -EINVAL;
#ifdef MTK_AUDIO_IPI_X6833B
	static_assert(IPI_IN_RV_SPK_PROCESS == 42 && RVSPKPROCESS_FEATURE_ID == 14);
	if (pin->mbox != 2 || pin->msg_size != 8)
		return -EINVAL;
#endif
	irq = boxes->info_table[pin->mbox].irq_num;
	if (irq <= 0)
		return -ENXIO;
	/* The mailbox copies all eight slots before calling the consumer of
	 * the first four. The receive buffer must hold the entire pin.
	 */
	buf = devm_kcalloc(audio->dev, pin->msg_size, MBOX_SLOT_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	ret = audio_task_register_callback(TASK_SCENE_RV_SPK_PROCESS, scp_audio_pcm_ipi_recv);
	if (ret)
		return ret;
	/* Registration updates the IRQ handler, buffer and private data separately. */
	disable_irq(irq);
	ret = mtk_ipi_register(&scp_ipidev, IPI_IN_RV_SPK_PROCESS,
			       scp_audio_mbox_recv_handler, audio, buf);
	enable_irq(irq);
	if (ret != IPI_ACTION_DONE) {
		audio_task_unregister_callback(TASK_SCENE_RV_SPK_PROCESS, scp_audio_pcm_ipi_recv);
		return ret == IPI_DUPLEX ? -EBUSY : -ENODEV;
	}
	speaker_irq = irq;
	return 0;
}

void scp_audio_detach(struct mtk_scp_audio_base *audio)
{
	struct mtk_mbox_pin_recv *pin = scp_ipidev.table[IPI_IN_RV_SPK_PROCESS].pin_recv;

	WRITE_ONCE(rv_standby, true);
	/* disable_irq() synchronizes the shared line. No deferred tasklet
	 * retains this device or its receive buffer past the handler.
	 */
	disable_irq(speaker_irq);
	if (pin->prdata == audio)
		mtk_ipi_unregister(&scp_ipidev, IPI_IN_RV_SPK_PROCESS);
	enable_irq(speaker_irq);
	speaker_irq = 0;
	audio_task_unregister_callback(TASK_SCENE_RV_SPK_PROCESS, scp_audio_pcm_ipi_recv);
	scp_pcm_quiesce();
}

static int mtk_scp_audio_probe(struct snd_soc_component *component)
{
	return snd_soc_add_component_controls(component, scp_audio_platform_kcontrols,
					      ARRAY_SIZE(scp_audio_platform_kcontrols));
}

const struct snd_soc_component_driver mtk_scp_audio_pcm_platform = {
	.name = AFE_SCP_AUDIO_NAME,
	.probe = mtk_scp_audio_probe,
	.open = mtk_scp_audio_pcm_open,
	.close = mtk_scp_audio_pcm_close,
	.hw_params = mtk_scp_audio_pcm_hw_params,
	.hw_free = mtk_scp_audio_pcm_hw_free,
	.prepare = mtk_scp_audio_pcm_hw_prepare,
	.trigger = mtk_scp_audio_pcm_hw_trigger,
	.pointer = mtk_scp_audiohw_pcm_pointer,
	.copy = mtk_scp_audio_pcm_copy,
};
EXPORT_SYMBOL_GPL(mtk_scp_audio_pcm_platform);

MODULE_DESCRIPTION("Mediatek scp audio pcm platform driver");
MODULE_AUTHOR("Zhixiong Wang<zhixiong.wang@mediatek.com>");
MODULE_LICENSE("GPL v2");
