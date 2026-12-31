/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef X6833B_CAP_H
#define X6833B_CAP_H

/* V753 v3avpud uses two different 5.10 message headers, even though
 * both tables have the same row format. All addresses here are wire
 * fields: the only nonzero AP cookie we send is the device context ID.
 */
#include "mtk_vcu.h"

struct x6833b_dec_query {
	u32 command, context, id, pad;
	u64 cookie, data;
};

struct x6833b_enc_query {
	u32 command, id;
	u64 cookie, data;
};

struct x6833b_dec_reply {
	u32 command, context;
	s32 status;
	u32 pad;
	u64 cookie;
	u32 id, pad2;
	u64 data;
	u32 table, pad3;
};

struct x6833b_enc_reply {
	u32 command;
	s32 status;
	u64 cookie;
	u32 id, pad;
	u64 data;
	u32 table, pad2;
};

static_assert(sizeof(struct x6833b_dec_query) == 32);
static_assert(sizeof(struct x6833b_enc_query) == 24);
static_assert(sizeof(struct x6833b_dec_reply) == 48);
static_assert(sizeof(struct x6833b_enc_reply) == 40);
static_assert(offsetof(struct x6833b_dec_reply, table) == 40);
static_assert(offsetof(struct x6833b_enc_reply, table) == 32);
static_assert(sizeof(struct mtk_video_fmt) == 16);
static_assert(sizeof(struct mtk_codec_framesizes) == 40);
static_assert(offsetof(struct mtk_codec_framesizes, stepwise) == 16);

/* One table and one VCU queue per direction. These locks are local to
 * each codec module. No change to the common provider's instance ABI.
 */
static DEFINE_MUTEX(x6833b_query_lock);
static DEFINE_MUTEX(x6833b_reply_lock);
static struct {
	struct mtk_vcodec_ctx *ctx;
	pid_t pid;
	u32 id;
	int result;
	bool pending;
} x6833b_query;

static bool x6833b_legacy_ipi(struct platform_device *pdev)
{
	return pdev && VCU_FPTR(vcu_compare_version) &&
		VCU_FPTR(vcu_compare_version)(pdev, MTK_VCU_IPI_VERSION) < 0;
}

static void x6833b_begin_query(struct mtk_vcodec_ctx *ctx, int daemon, u32 id)
{
	mutex_lock(&x6833b_reply_lock);
	x6833b_query.ctx = ctx;
	x6833b_query.pid = daemon;
	x6833b_query.id = id;
	x6833b_query.result = -EPROTO;
	x6833b_query.pending = true;
	mutex_unlock(&x6833b_reply_lock);
}

static int x6833b_end_query(int ret)
{
	mutex_lock(&x6833b_reply_lock);
	if (!ret)
		ret = x6833b_query.result;
	x6833b_query.ctx = NULL;
	x6833b_query.pending = false;
	mutex_unlock(&x6833b_reply_lock);
	return ret;
}

static int x6833b_copy_caps(struct platform_device *pdev, u32 table, unsigned int count,
			    struct mtk_video_fmt *formats, struct mtk_codec_framesizes *sizes)
{
	size_t stride = x6833b_query.id ? 36 : 12;
	size_t bytes = count * stride;
	const u8 *first, *last;
	unsigned int i;

	/* vcu_mapping_dm_addr() validates only a single byte. Require the
	 * entire 32-bit table to map to the same contiguous allocation.
	 */
	if (!table || !IS_ALIGNED(table, 4) || table > U32_MAX - (bytes - 1))
		return -ERANGE;
	first = VCU_FPTR(vcu_mapping_dm_addr)(pdev, table);
	last = VCU_FPTR(vcu_mapping_dm_addr)(pdev, table + bytes - 1);
	if (!first || !last || (uintptr_t)last - (uintptr_t)first != bytes - 1)
		return -ERANGE;

	for (i = 0; i < count; i++, first += stride) {
		/* The BSP inserts a reserved word after the three common fields. */
		if (x6833b_query.id) {
			memcpy(&sizes[i], first, 12);
			sizes[i].reserved = 0;
			memcpy(&sizes[i].stepwise, first + 12, sizeof(sizes[i].stepwise));
		} else {
			memcpy(&formats[i], first, 12);
			formats[i].reserved = 0;
		}
	}
	return 0;
}

static int x6833b_cap_reply(struct mtk_vcodec_dev *dev, const void *data, u32 len,
			    unsigned int count, struct mtk_video_fmt *formats,
			    struct mtk_codec_framesizes *sizes)
{
	struct mtk_vcodec_ctx *ctx = &dev->dev_ctx;
	struct task_struct *task = NULL;
	u32 table, id;
	s32 status;
	int ret = -EINVAL;
	bool owner;

	VCU_FPTR(vcu_get_task)(&task, 0);
	owner = task && task == current->group_leader;
	VCU_FPTR(vcu_put_task)();
	if (!owner)
		return -EINVAL;

	mutex_lock(&dev->ctx_mutex);
	if (!ctx->drv_handle || list_empty(&ctx->list))
		goto out;
	mutex_lock(&ctx->ipi_use_lock);
	mutex_lock(&x6833b_reply_lock);
	if (!x6833b_query.pending || x6833b_query.ctx != ctx ||
	    x6833b_query.pid != current->tgid)
		goto unlock;

	/* An unrelated context must not complete this request. V753 clears
	 * the decoder's context word, but echoes the full 64-bit cookie.
	 */
	if (ctx->type == MTK_INST_DECODER) {
		struct x6833b_dec_reply r;

		if (len != sizeof(r))
			goto bad_size;
		memcpy(&r, data, sizeof(r));
		if (r.cookie != ctx->id || (r.context && r.context != ctx->id))
			goto unlock;
		id = r.id - 8;
		status = r.status;
		table = r.table;
	} else {
		struct x6833b_enc_reply r;

		if (len != sizeof(r))
			goto bad_size;
		memcpy(&r, data, sizeof(r));
		if (r.cookie != ctx->id)
			goto unlock;
		id = r.id;
		status = r.status;
		table = r.table;
	}
	if (id != x6833b_query.id)
		x6833b_query.result = -EPROTO;
	else if (status)
		x6833b_query.result = -EIO;
	else
		x6833b_query.result = x6833b_copy_caps(dev->vcu_plat_dev, table, count,
						       formats, sizes);
	goto complete;
bad_size:
	x6833b_query.result = -EMSGSIZE;
complete:
	/* Acknowledge a matched error to the transport too. Otherwise a
	 * rejected table triggers a five-second timeout and kills vpud.
	 */
	x6833b_query.pending = false;
	ret = 0;
unlock:
	mutex_unlock(&x6833b_reply_lock);
	mutex_unlock(&ctx->ipi_use_lock);
out:
	mutex_unlock(&dev->ctx_mutex);
	return ret;
}
#endif
