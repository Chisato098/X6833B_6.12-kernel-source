/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _TRANCAM_ELAPSEDTIME_H
#define _TRANCAM_ELAPSEDTIME_H

#include <linux/time64.h>

/* The camera ABI exports two pointer objects, not text symbols. */
extern void (*perf_elapsedtime_init_fp)(struct timespec64 *start);
extern void (*perf_elapsedtime_fp)(struct timespec64 *start, char *tag, int index);

#endif
