/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef X6833B_DRM_H
#define X6833B_DRM_H

struct drm_crtc;
struct drm_crtc_state;
struct drm_device;
struct drm_file;
struct drm_mtk_layering_info;
struct file;
struct cmdq_pkt;
struct mtk_ddp_comp;
struct mtk_drm_crtc;
struct mtk_drm_panels_info;
struct mtk_drm_pq_param;

/* Only the separate X6833B build links these functions. */
extern atomic_t x6833b_rdma_eof;
bool x6833b_skip_config(struct drm_crtc *crtc, const struct drm_crtc_state *state);
long x6833b_drm_ioctl(struct file *file, unsigned int cmd, unsigned long arg);
long mtk_drm_compat_ioctl(struct file *file, unsigned int cmd, unsigned long arg);
int x6833b_run_layers(struct drm_device *dev, struct drm_mtk_layering_info *info);
int x6833b_read_panels(struct drm_device *dev, struct mtk_drm_panels_info *info);
long x6833b_pq_ioctl(struct file *file, unsigned int cmd, void __user *arg);
int x6833b_pq_apply(struct drm_device *dev, struct drm_file *file,
		    struct mtk_drm_pq_param *request, unsigned int trigger);
void x6833b_ccorr_level(struct mtk_drm_crtc *crtc, int connector, int level);
struct mtk_ddp_comp *x6833b_gamma_target(struct mtk_drm_crtc *crtc,
					const struct mtk_drm_pq_param *request);
int x6833b_gamma_commit(struct mtk_ddp_comp *comp, struct cmdq_pkt *pkt,
			const struct mtk_drm_pq_param *request);

#endif
