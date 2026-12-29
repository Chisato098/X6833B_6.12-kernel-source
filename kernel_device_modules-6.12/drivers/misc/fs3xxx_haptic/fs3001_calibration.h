/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _FS3001_CALIBRATION_H
#define _FS3001_CALIBRATION_H

/* Integer forms of the established FS3001 trim formulas. No measured input may
 * overflow, divide by zero or turn a failed measurement into a default success.
 */
#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/types.h>
typedef u64 fs3001_u64;
typedef s64 fs3001_s64;
#else
#include <errno.h>
#include <stdint.h>
typedef uint64_t fs3001_u64;
typedef int64_t fs3001_s64;
#endif

#define FS3001_RTP_MAX_BYTES 528000U /* 11 seconds at the maximum 48-kHz rate. */

static inline unsigned int fs3001_ram_effect(unsigned int effect)
{
	/* Pinned stock switch mask 0x11b and its nine-entry remap table. */
	switch (effect) {
	case 1:
	case 2:
	case 9:
		return 3;
	case 4:
		return 8;
	case 5:
		return 6;
	default:
		return effect;
	}
}

static inline int fs3001_rtp_theory_us(unsigned int length, unsigned int rate,
				      fs3001_u64 *duration)
{
	if (!duration || !length || length > FS3001_RTP_MAX_BYTES ||
	    (rate != 12000 && rate != 24000 && rate != 48000))
		return -EINVAL;
	*duration = (fs3001_u64)length * 1000000 / rate;
	return 0;
}

static inline int fs3001_osc_trim_code(fs3001_u64 theory, fs3001_u64 observed,
				      unsigned int *code)
{
	fs3001_u64 difference;
	fs3001_s64 delta, value;

	if (!code || !theory || !observed || theory > 11000000 || observed > 11000000)
		return -EINVAL;
	difference = theory > observed ? theory - observed : observed - theory;
	if (difference > theory / 50)
		return -ERANGE;
	if (!difference) {
		*code = 0x90;
		return 0;
	}
	delta = (fs3001_s64)observed - (fs3001_s64)theory;
	value = (100 * delta + 257064068) / 1776596;
	if (value < 0 || value > 255)
		return -ERANGE;
	*code = value;
	return 0;
}

static inline int fs3001_f0_trim_code(unsigned int measured, unsigned int reference,
				     unsigned int *code)
{
	fs3001_s64 deviation, value;

	if (!code || !measured || !reference)
		return -EINVAL;
	deviation = (fs3001_s64)((fs3001_u64)measured * 1000000000 / reference) - 1000000000;
	value = (deviation + 257064068) / 1776596;
	if (value < 0 || value > 255)
		return -ERANGE;
	*code = value;
	return 0;
}

static inline int fs3001_lra_resistance(unsigned int offset, unsigned int sample,
				       unsigned int gain, unsigned int *resistance)
{
	unsigned int value;

	/* Keep the stock integer scaling without allowing unsigned subtraction of
	 * a failed/reversed SAR measurement to become a plausible resistance.
	 */
	if (!resistance || offset < 506 || offset > 518 || sample > 1023 ||
	    sample >= offset || !gain || gain > 4000)
		return -ERANGE;
	value = (offset - sample) * 428600U / (1024 * gain) * 100;
	if (!value)
		return -ERANGE;
	*resistance = value;
	return 0;
}
#endif
