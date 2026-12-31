// SPDX-License-Identifier: GPL-2.0-only
/* QEMU only. Bind the actual MT6789 mode_config without platform probing. */
#include "kms_replay.h"

void replay_bind_driver(struct drm_device *dev)
{
	struct mtk_drm_private *priv = dev->dev_private;

	priv->mmsys_dev = dev->dev;
	INIT_WORK(&priv->commit.work, mtk_atomic_work);
	atomic_set(&priv->kernel_pm.wakelock_cnt, -1);
	atomic_set(&priv->kernel_pm.status, KERNEL_PM_RESUME);
	init_waitqueue_head(&priv->kernel_pm.wq);
	dev->mode_config.funcs = &mtk_drm_mode_config_funcs;
}
