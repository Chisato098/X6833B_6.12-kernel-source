// SPDX-License-Identifier: GPL-2.0-only
/* Only in the diskless test module, after drm_dev_unregister(). Kbuild
 * includes mtk_fence.c above, so we can check and drain its private pool.
 */
#include "kms_replay.h"

void replay_fence_stop(void)
{
	struct mtk_fence_buf_info *buf, *next;
	unsigned int sessions = 0, timelines = 0, pending = 0, freed = 0;

	for (int i = 0; i < ARRAY_SIZE(_mtk_fence_context); i++) {
		struct mtk_fence_session_sync_info *ctx = &_mtk_fence_context[i];

		if (ctx->session_id == ~0U)
			continue;
		sessions++;
		for (int j = 0; j < ARRAY_SIZE(ctx->session_layer_info); j++) {
			struct mtk_fence_info *layer = &ctx->session_layer_info[j];

			if (!list_empty(&layer->buf_list)) {
				pending++;
				mtk_release_layer_fence(ctx->session_id, j);
			}
			if (layer->timeline) {
				mtk_sync_timeline_destroy(layer->timeline);
				layer->timeline = NULL;
				timelines++;
			}
		}
	}
	list_for_each_entry_safe(buf, next, &info_pool_head, list) {
		list_del(&buf->list);
		kfree(buf);
		freed++;
	}
	pr_notice("KMS_SYNC_STOP:sessions=%u timelines=%u pending=%u freed=%u\n",
		  sessions, timelines, pending, freed);
}
