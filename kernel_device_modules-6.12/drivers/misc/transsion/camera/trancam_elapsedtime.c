// SPDX-License-Identifier: GPL-2.0-only
/* X6833B V908 camera timing interface. Callers own their timestamps. */

#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/timekeeping.h>

#include "trancam_elapsedtime.h"

static void trancam_start(struct timespec64 *start)
{
	if (start)
		ktime_get_real_ts64(start);
}

static void trancam_report(struct timespec64 *start, char *tag, int index)
{
	struct timespec64 now, elapsed;
	u64 us;

	if (!start || !tag || !timespec64_valid_strict(start))
		return;
	ktime_get_real_ts64(&now);
	/* A wall clock correction must not produce a wrapped duration. */
	if (timespec64_compare(&now, start) < 0)
		return;
	elapsed = timespec64_sub(now, *start);
	us = div_u64(timespec64_to_ns(&elapsed), NSEC_PER_USEC);
	pr_info("[PerformanceFlow][%s] idx = %d, Profile = %llu us\n", tag, index, us);
}

/* Consumers hold normal module references for the life of these pointers. */
typeof(trancam_start) *perf_elapsedtime_init_fp __ro_after_init = trancam_start;
EXPORT_SYMBOL_GPL(perf_elapsedtime_init_fp);

typeof(trancam_report) *perf_elapsedtime_fp __ro_after_init = trancam_report;
EXPORT_SYMBOL_GPL(perf_elapsedtime_fp);

MODULE_DESCRIPTION("Transsion X6833B camera operation timings");
MODULE_LICENSE("GPL v2");
