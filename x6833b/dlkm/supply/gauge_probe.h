/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_GAUGE_PROBE_H
#define _X6833B_GAUGE_PROBE_H

#include "x6833b_gauge.h"
#include "mtk_battery_daemon.h"

extern struct fg_temp fg_temp_table[];
int fg_prop_control_init(struct mtk_battery *gm);
void fg_custom_init_from_header(struct mtk_battery *gm);
void fg_custom_init_from_dts(struct platform_device *pdev, struct mtk_battery *gm);
void fg_daemon_send_data(struct mtk_battery *gm, int cmd, char *rcv, char *ret, int hash);
int probe_battery_set(struct mtk_battery *gm, enum battery_property bp, int val);

#endif
