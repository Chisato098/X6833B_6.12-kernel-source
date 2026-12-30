/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef X6833B_PQ_REPLAY_H
#define X6833B_PQ_REPLAY_H

struct drm_device;
struct drm_file;
struct mtk_ddp_comp;

int replay_aal(struct mtk_ddp_comp *comp, struct drm_device *dev);
int replay_ccorr(struct mtk_ddp_comp *comp, struct drm_device *dev);
int replay_color(struct mtk_ddp_comp *comp, struct drm_device *dev);
int replay_gamma(struct mtk_ddp_comp *comp, struct drm_device *dev);
int replay_dither(struct mtk_ddp_comp *comp, struct drm_device *dev);
void replay_eof(struct mtk_ddp_comp *comp);
int replay_pq_start(struct drm_device *dev);
void replay_pq_stop(void);
int replay_control(struct drm_device *dev, void *data, struct drm_file *file);

#endif
