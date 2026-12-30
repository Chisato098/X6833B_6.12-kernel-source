/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef X6833B_DRM_H
#define X6833B_DRM_H

struct drm_device;
struct drm_mtk_layering_info;
struct file;
struct mtk_drm_panels_info;

/* Only the separate X6833B lab build links these functions. */
long x6833b_drm_ioctl(struct file *file, unsigned int cmd, unsigned long arg);
long mtk_drm_compat_ioctl(struct file *file, unsigned int cmd, unsigned long arg);
int x6833b_run_layers(struct drm_device *dev, struct drm_mtk_layering_info *info);
int x6833b_read_panels(struct drm_device *dev, struct mtk_drm_panels_info *info);

#endif
