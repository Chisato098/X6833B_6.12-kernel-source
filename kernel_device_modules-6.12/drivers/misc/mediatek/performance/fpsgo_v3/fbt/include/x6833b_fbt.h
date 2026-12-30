/* SPDX-License-Identifier: GPL-2.0-only */
/* Included by the board's FBT implementation after fbt_enhance_floor(). */
#include "x6833b_performance.h"

static const struct x6833b_forecast *forecast;
static int floor_bound, floor_opp, floor_kmin, floor_variance;
static int dynamic_time, offset_a, offset_b, game_poll, game_frame;

static const struct x6833b_setting fbt_settings[] = {
	{ PNP_ADJUST, &adjust_loading, 1 },
	{ PNP_LOADING, &loading_th, 100 },
	{ PNP_LIGHT, &loading_policy, 100, true },
	{ PNP_BHR, &bhr, 100 },
	{ PNP_BHR_OPP, &bhr_opp, 100 },
	{ PNP_BOUND, &floor_bound, WINDOW },
	{ PNP_FLOOR, &floor_opp, 100 },
	{ PNP_KMIN, &floor_kmin, WINDOW },
	{ PNP_VARIANCE, &floor_variance, 100 },
	{ PNP_RESCUE, &rescue_percent, 100 },
	{ PNP_MIN, &min_rescue_percent, 100 },
	{ PNP_SHORT, &short_rescue_ns, NSEC_PER_SEC },
	{ PNP_ENHANCE, &rescue_enhance_f, 100, true },
	{ PNP_OPP_C, &rescue_opp_c, 100 },
	{ PNP_OPP_F, &rescue_opp_f, 100 },
	{ PNP_DEQ, &deqtime_bound, NSEC_PER_SEC, true },
	{ PNP_TIME, &dynamic_time, 1, true },
	{ PNP_OFFSET_A, &offset_a, 9000000, true },
	{ PNP_OFFSET_B, &offset_b, 9000000, true },
	{ PNP_RETARGET, &aa_retarget, 1 },
	{ PNP_GCC, &gcc_enable, 1 },
	{ PNP_QR, &qr_enable, 1 },
	{ PNP_SECOND, &rescue_second_enable, 1 },
	{ PNP_GROUP, &rescue_second_group, 1 },
	{ PNP_AFFINITY, &boost_affinity, 1 },
	{ PNP_GBE1, &game_poll, 1 },
	{ PNP_GBE2, &game_frame, 1 },
};

int x6833b_forecast_register(const struct x6833b_forecast *ops)
{
	int ret = 0;

	if (!ops || !ops->control || !ops->predict)
		return -EINVAL;
	mutex_lock(&fbt_mlock);
	if (forecast)
		ret = -EBUSY;
	else
		forecast = ops;
	mutex_unlock(&fbt_mlock);
	return ret;
}
EXPORT_SYMBOL_GPL(x6833b_forecast_register);

void x6833b_forecast_unregister(const struct x6833b_forecast *ops)
{
	mutex_lock(&fbt_mlock);
	if (forecast == ops)
		forecast = NULL;
	mutex_unlock(&fbt_mlock);
}
EXPORT_SYMBOL_GPL(x6833b_forecast_unregister);

ssize_t x6833b_fbt_setting(enum x6833b_key key, const char *in, size_t len, char *out)
{
	ssize_t ret;
	int value;

	mutex_lock(&fbt_mlock);
	if (key >= PNP_FORECAST) {
		ret = forecast ? forecast->control(key, in, len, out) : -ENODEV;
	} else if (key == PNP_ULTRA || key == PNP_CEILING) {
		if (out) {
			value = !!(enable_ceiling & BIT(FPSGO_CEILING_PROCFS));
			ret = key == PNP_ULTRA ? sysfs_emit(out, "%d\n", ultra_rescue) :
						 sysfs_emit(out, "%d", value);
		} else if (!in || kstrtoint(in, 10, &value) || (value != 0 && value != 1)) {
			ret = -EINVAL;
		} else {
			if (key == PNP_ULTRA)
				fbt_set_ultra_rescue_locked(value);
			else if (value)
				enable_ceiling |= BIT(FPSGO_CEILING_PROCFS);
			else
				enable_ceiling &= ~BIT(FPSGO_CEILING_PROCFS);
			ret = len;
		}
	} else {
		ret = x6833b_scalar(fbt_settings, ARRAY_SIZE(fbt_settings), key, in, len, out);
	}
	mutex_unlock(&fbt_mlock);
	return ret;
}
EXPORT_SYMBOL_GPL(x6833b_fbt_setting);

/* Align the end of the budget with the leading/trailing vsync guards.
 * Keep at least one ms for FBT and leave cooled budgets alone.
 */
static u64 frame_budget(u64 target, u64 ts, u64 vsync, int period, bool cooling)
{
	u32 phase, gap, cut;

	if (!dynamic_time || cooling || !vsync || ts < vsync || period < NSEC_PER_MSEC ||
	    target <= NSEC_PER_MSEC || target > NSEC_PER_SEC || ts - vsync > NSEC_PER_SEC)
		return target;
	div_u64_rem(ts - vsync + target, period, &phase);
	if (phase < (offset_b ?: 2 * NSEC_PER_MSEC)) {
		cut = (phase / NSEC_PER_MSEC + 1) * NSEC_PER_MSEC;
		return target > cut + NSEC_PER_MSEC ? target - cut : NSEC_PER_MSEC;
	}
	gap = period - phase;
	if (gap > (offset_a ?: 2 * NSEC_PER_MSEC))
		target += rounddown(gap - (offset_a ?: 2 * NSEC_PER_MSEC), NSEC_PER_MSEC);
	return target;
}

/* Preserve the base policy unless PNP explicitly enables a rule. The
 * existing thermal, isolation and capacity limits still run afterwards.
 */
static int frame_weight(const struct x6833b_frame *f, int weight)
{
	u32 ranked[WINDOW];
	int i, j, n = 0, high = 0, late = 0;

	if (f->cooling || !f->budget || f->budget > NSEC_PER_SEC || weight <= 0 || weight > 100)
		return weight;
	if (forecast)
		weight = clamp(forecast->predict(f, weight), 1, 100);
	if (!floor_bound && !game_poll && !game_frame)
		return weight;
	for (i = 0; i < WINDOW; i++) {
		u32 cpu = f->history[i];

		if (!cpu || cpu > NSEC_PER_SEC)
			continue;
		if ((u64)cpu * 100 > f->budget * (100 + floor_variance))
			high++;
		if (cpu >= f->budget)
			late++;
		for (j = n; j && ranked[j - 1] > cpu; j--)
			ranked[j] = ranked[j - 1];
		ranked[j] = cpu;
		n++;
	}
	if (floor_bound && high >= floor_bound && n >= floor_kmin && floor_kmin &&
	    cluster_num > 0 && nr_freq_cpu > 0 && cpu_dvfs) {
		int extra = div64_u64((u64)ranked[n - floor_kmin] * 100, f->budget);

		weight = fbt_enhance_floor(weight, min(floor_opp, nr_freq_cpu - 1),
					   clamp(extra - 100, 0, 100));
	}
	/* The first game rule uses sustained pressure, the second a missed
	 * deadline accompanied by a busy render dependency.
	 */
	if (game_poll && n >= 4 && 2 * late >= n)
		weight += 5;
	if (game_frame && f->period > f->budget && f->worker && f->load >= 80)
		weight += 5;
	return clamp(weight, 1, 100);
}

static int tune_frame(struct render_info *thr, u64 ts, u64 target, int fps, int weight,
		      bool cooling)
{
	struct x6833b_frame f = {
		.pid = thr->pid, .tgid = thr->tgid, .buf = thr->buffer_id,
		.ts = ts, .period = thr->Q2Q_time, .cpu = thr->running_time,
		.budget = target, .fps = fps, .cooling = cooling,
	};
	int i;

	if (!forecast && !floor_bound && !game_poll && !game_frame)
		return weight;
	BUILD_BUG_ON(WINDOW != X6833B_HISTORY);
	for (i = 0; i < WINDOW; i++)
		f.history[i] = min_t(u64, thr->boost_info.frame_info[i].running_time, U32_MAX);
	if (thr->dep_arr) {
		for (i = 0; i < min_t(int, thr->dep_valid_size, MAX_DEP_NUM); i++) {
			if (thr->dep_arr[i].loading > f.load && thr->dep_arr[i].pid != f.pid) {
				f.load = thr->dep_arr[i].loading;
				f.worker = thr->dep_arr[i].pid;
			}
		}
	}
	return frame_weight(&f, weight);
}

#ifdef X6833B_PERF_TEST
int x6833b_test_frame(struct x6833b_frame *f, int weight)
{
	mutex_lock(&fbt_mlock);
	f->budget = frame_budget(f->budget, f->ts, f->vsync, f->refresh_ns, f->cooling);
	weight = frame_weight(f, weight);
	mutex_unlock(&fbt_mlock);
	return weight;
}
EXPORT_SYMBOL_GPL(x6833b_test_frame);
#endif
