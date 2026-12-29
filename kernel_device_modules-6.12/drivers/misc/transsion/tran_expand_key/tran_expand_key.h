/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_TRAN_EXPAND_KEY_H
#define _X6833B_TRAN_EXPAND_KEY_H

#include <linux/types.h>

struct work_struct;

/* Key entries are IRQ-safe. Repeated presses do not count as new taps.
 * The init entry is idempotent; it never reinitializes a running timer.
 */
void tran_manual_hang_init(void);
void manual_hang_process(unsigned int code, unsigned short pressed);
void manual_hang_process_volumedown_mt6983(unsigned int event);
void lpr_trigger_mt6366(unsigned int event);
void lpr_trigger_mt6363(unsigned int event);
void lpr_work(struct work_struct *work);

#endif
