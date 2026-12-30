/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_PERFORMANCE_H
#define _X6833B_PERFORMANCE_H

#include <linux/kstrtox.h>
#include <linux/sysfs.h>

/* The vendor ABI is the file hierarchy, not the old kernel's private
 * render_info, task_struct or kobject layouts.
 */
enum x6833b_key {
	PNP_MWN, PNP_ACTIVITY, PNP_FOREGROUND, PNP_FOREGROUND_LIST, PNP_USAGE, PNP_MODE,
	PNP_ENABLE, PNP_BOOST, PNP_CONF, PNP_NOTIFY,
	PNP_SOFT, PNP_LIST, PNP_MARGIN, PNP_DBNC_A, PNP_DBNC_B, PNP_ERROR, PNP_QUANTILE,
	PNP_FIX, PNP_COMM, PNP_SELF,
	PNP_ADJUST, PNP_LOADING, PNP_LIGHT, PNP_BHR, PNP_BHR_OPP, PNP_BOUND, PNP_FLOOR,
	PNP_KMIN, PNP_VARIANCE, PNP_ULTRA, PNP_RESCUE, PNP_MIN, PNP_SHORT, PNP_ENHANCE,
	PNP_OPP_C, PNP_OPP_F, PNP_DEQ, PNP_TIME, PNP_OFFSET_A, PNP_OFFSET_B,
	PNP_RETARGET, PNP_GCC, PNP_QR, PNP_CEILING, PNP_SECOND, PNP_GROUP, PNP_AFFINITY,
	PNP_GBE1, PNP_GBE2, PNP_FORECAST, PNP_TASKS, PNP_COMMAND, PNP_STATUS,
};

struct x6833b_setting {
	enum x6833b_key key;
	int *value;
	int maximum;
	bool newline;
};

/* Caller holds the lock belonging to the actual 6.12 subsystem. */
static inline ssize_t x6833b_scalar(const struct x6833b_setting *table, int n,
				    enum x6833b_key key, const char *in, size_t len, char *out)
{
	int value, i;

	for (i = 0; i < n; i++) {
		if (table[i].key != key)
			continue;
		if (out)
			return sysfs_emit(out, table[i].newline ? "%d\n" : "%d",
					  *table[i].value);
		if (!in || kstrtoint(in, 10, &value) || value < 0 || value > table[i].maximum)
			return -EINVAL;
		WRITE_ONCE(*table[i].value, value);
		return len;
	}
	return -EINVAL;
}

#define X6833B_HISTORY 20

struct x6833b_frame {
	int pid;
	int tgid;
	u64 buf;
	u64 ts;
	u64 period;
	u64 cpu;
	u64 budget;
	u64 vsync;
	int refresh_ns;
	int fps;
	int worker;
	int load;
	u32 history[X6833B_HISTORY];
	bool cooling;
};

struct x6833b_forecast {
	ssize_t (*control)(enum x6833b_key key, const char *in, size_t len, char *out);
	int (*predict)(const struct x6833b_frame *frame, int weight);
};

ssize_t x6833b_fbt_setting(enum x6833b_key key, const char *in, size_t len, char *out);
ssize_t x6833b_fstb_setting(enum x6833b_key key, const char *in, size_t len, char *out);
int x6833b_forecast_register(const struct x6833b_forecast *ops);
void x6833b_forecast_unregister(const struct x6833b_forecast *ops);

#ifdef X6833B_PERF_TEST
int x6833b_test_target(const char *comm, int pid, int rate, int ceiling);
int x6833b_test_frame(struct x6833b_frame *frame, int weight);
#endif
#endif
