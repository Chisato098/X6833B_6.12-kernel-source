/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (c) 2019 MediaTek Inc. */
#ifndef _MTK_SPMTWAM_H
#define _MTK_SPMTWAM_H

#include <linux/types.h>

#define MONTYPE_RISING		0
#define MONTYPE_FALLING		1
#define MONTYPE_HIGH_LEVEL	2
#define MONITPE_LOW_LEVEL	3
#define SPEED_MODE_NORMAL	0
#define SPEED_MODE_SPEED	1
#define DEFAULT_MONTYPE		MONTYPE_HIGH_LEVEL
#define DEFAULT_SPEED_MODE	SPEED_MODE_SPEED
#define TWAM_PERIOD_MS		1000
#define WINDOW_LEN_SPEED	(TWAM_PERIOD_MS * 0x65b8)
#define WINDOW_LEN_NORMAL	(TWAM_PERIOD_MS * 0xd)
#define GET_EVENT_RATIO_SPEED(x)	((x) / (WINDOW_LEN_SPEED / 1000))
#define GET_EVENT_RATIO_NORMAL(x) ((x) / (WINDOW_LEN_NORMAL / 1000))

struct spmtwam_channel {
	u32 signal;
	u32 id;
	u32 montype;
};

struct spmtwam_cfg {
	struct spmtwam_channel ch[4];
	u32 spmtwam_speed_mode;
	u32 spmtwam_window_len;
};

struct spmtwam_result {
	struct spmtwam_cfg cfg;
	u32 value[4];
};

typedef void (*spmtwam_handler_t)(struct spmtwam_result *result);

/* The callback runs in IRQ context. Stop from task context before unload. */
int spmtwam_monitor(bool enable, struct spmtwam_cfg *cfg, spmtwam_handler_t handler);

#endif
