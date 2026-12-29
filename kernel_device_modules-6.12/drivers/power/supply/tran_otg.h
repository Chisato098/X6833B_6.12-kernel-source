/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_TRAN_OTG_H
#define _X6833B_TRAN_OTG_H
#include <linux/types.h>

int tran_set_otg_plug_in(bool plugged);
int tran_otg_enable_vbus(int mode);
int tran_get_otg_plug_in(void);
int tran_get_otg_hight_temp_flag(void);
int tran_get_otg_enable(void);
int emark_line_check(void);

#endif
