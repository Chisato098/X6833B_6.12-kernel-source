/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef X6833B_KMS_REPLAY_H
#define X6833B_KMS_REPLAY_H

struct drm_device;
struct drm_mode_create_dumb;
struct drm_file;
struct drm_crtc;
struct drm_display_mode;
struct mtk_ddp_comp;
struct cmdq_pkt;

int mtk_drm_get_display_caps_ioctl(struct drm_device *dev, void *data, struct drm_file *file);
int mtk_drm_get_info_ioctl(struct drm_device *dev, void *data, struct drm_file *file);
void replay_bind_driver(struct drm_device *dev);
int replay_kms_init(struct drm_device *dev, const struct drm_display_mode *mode);
void replay_kms_stop(struct drm_device *dev);
void replay_fence_stop(void);
int replay_dumb_create(struct drm_file *file, struct drm_device *dev,
		       struct drm_mode_create_dumb *args);
int replay_read_ovl(struct drm_device *dev, void *data, struct drm_file *file);
int replay_ovl_write(dma_addr_t addr, u32 value, u32 mask);
int replay_start_ovl(struct drm_crtc *crtc);
void replay_bind_ovl(struct drm_crtc *crtc, struct mtk_ddp_comp *output);
struct mtk_ddp_comp *replay_ccorr_caps(void);
extern struct cmdq_pkt replay_ovl_packet;

#endif
