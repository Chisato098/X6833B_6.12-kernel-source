/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _TRANSSION_SD_TRAY_H
#define _TRANSSION_SD_TRAY_H

#include <linux/types.h>

/* V908 uses this name for the notification from the MMC host. */
void tran_get_sd_tray_insert_status(u8 inserted);

#endif
