/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_GAUGE_H
#define _X6833B_GAUGE_H

#include <linux/of.h>
#include <linux/platform_device.h>

#include "mtk_battery.h"
#include "mtk_gauge.h"

/* V753 libfgauge_gm30 advertises 118 daemon and 17 kernel commands.
 * Select the existing in-kernel algorithm before publishing this gauge,
 * without depending on the legacy daemon reaching its version exchange.
 * Leave recovery, KPOC, factory and all other boards on their usual paths.
 */
static inline bool x6833b_kernel_gauge(const struct mtk_battery *gm)
{
#ifdef X6833B_V753_GAUGE
	return gm->bootmode == 0 && !gm->disableGM30 && !gm->is_evb_board &&
		of_device_is_compatible(of_root, "mediatek,MT6789") &&
		of_property_match_string(of_root, "model-external-name", "Infinix X6833B") == 0 &&
		of_device_is_compatible(gm->gauge->pdev->dev.of_node, "mediatek,mt6358-gauge");
#else
	return false;
#endif
}

static inline bool x6833b_replay_soc(const struct mtk_battery_manager *bm)
{
	const struct mtk_battery *gm = bm->gm1;

	return bm->gm_no == 1 && IS_ERR_OR_NULL(bm->bs_data.chg_psy) &&
		gm->algo.active && gm->init_flag == 1 && !gm->disableGM30 &&
		!gm->bat_plug_out && (bm->bootmode == 2 ||
		(bm->bootmode == 0 && x6833b_kernel_gauge(gm)));
}

#endif
