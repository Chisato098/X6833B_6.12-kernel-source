/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_FRAME_TIME_H
#define _X6833B_FRAME_TIME_H

#include <linux/math64.h>
#include <linux/time64.h>

#define FRAME_GAP (NSEC_PER_SEC / 4)
#define FPS_WINDOW 7

struct frame_filter {
	u64 level;
	u64 second;
};

static inline u64 frame_overlap(u64 start, u64 end, u64 left, u64 right)
{
	u64 lo = max(start, left);
	u64 hi = min(end, right);

	return hi > lo ? hi - lo : 0;
}

/* Brown's double exponential smoothing when the app has requested EMA2.
 * All inputs to the two filters are bounded by FRAME_GAP.
 */
static inline u64 frame_predict(struct frame_filter *f, u64 sample, int alpha, bool ema2)
{
	if (!f->level) {
		f->level = sample;
		f->second = sample;
		return sample;
	}
	f->level = div_u64(sample * alpha + f->level * (10 - alpha), 10);
	f->second = div_u64(f->level * alpha + f->second * (10 - alpha), 10);
	if (!ema2)
		return f->level;
	return clamp_t(s64, (s64)(2 * f->level) - (s64)f->second, 1, FRAME_GAP);
}

/* A median suppresses a single dropped frame. Snap only within 3% of a
 * common cadence; the final result still obeys the current display limit.
 */
static inline int frame_cadence(const u32 *period, unsigned int n, int ceiling)
{
	static const int rates[] = { 24, 25, 30, 40, 45, 48, 50, 60, 72, 75, 80, 90, 100, 120 };
	u32 sorted[FPS_WINDOW];
	int fps, best, error, diff;
	unsigned int i, j;

	if (n < 3 || n > FPS_WINDOW || ceiling <= 0)
		return 0;
	for (i = 0; i < n; i++) {
		if (period[i] < NSEC_PER_MSEC || period[i] > FRAME_GAP)
			return 0;
		for (j = i; j && sorted[j - 1] > period[i]; j--)
			sorted[j] = sorted[j - 1];
		sorted[j] = period[i];
	}
	fps = DIV_ROUND_CLOSEST(NSEC_PER_SEC, sorted[n / 2]);
	best = fps;
	error = fps * 3 / 100 + 1;
	for (i = 0; i < ARRAY_SIZE(rates); i++) {
		diff = abs(rates[i] - fps);
		if (diff < error) {
			best = rates[i];
			error = diff;
		}
	}
	return clamp(best, 1, ceiling);
}

#endif
