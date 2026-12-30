/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _TRAN_GAUGE_SAMPLE_H
#define _TRAN_GAUGE_SAMPLE_H
#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/limits.h>
#else
#include <errno.h>
#include <limits.h>
#endif

/* MT6358 CAR is a signed one's-complement count. Preserve the legacy
 * gauge's two zero sentinels and rounding before shunt/tune correction.
 * Linux power_supply returns uAh; do all products in 64 bits.
 */
static inline int tran_car_uah(unsigned int low, unsigned int high,
		int shunt, int tune, int *out)
{
	unsigned int raw;
	long long car;

	if (low > 0xffff || high > 0xffff || shunt <= 0 || tune <= 0)
		return -ERANGE;
	raw = (low >> 11) | ((high & 0x7fff) << 5);
	car = !raw || raw == 0xfffff ? 0 : (high & 0x8000 ? 0xfffff - raw : raw);
	car = (car * 108507 / 10000 + 5) / 10;
	car = (car * 100 / shunt) * tune / 1000;
	if (car > INT_MAX / 100)
		return -ERANGE;
	*out = (high & 0x8000 ? -car : car) * 100;
	return 0;
}

/* V908 .text 0x71c4..0x7240 stores tran_Q_diff directly in g_tran_qmax.
 * The estimator at 0x414..0x470 uses mAh for Qmax and 0.1 mAh for CAR.
 */
static inline int tran_gauge_units(int full_uah, int car_uah, int *qmax, int *fg)
{
	if (full_uah < 2000 || full_uah % 1000 || car_uah % 100)
		return -ERANGE;
	*qmax = full_uah / 1000;
	*fg = car_uah / 100;
	return 0;
}
#endif
