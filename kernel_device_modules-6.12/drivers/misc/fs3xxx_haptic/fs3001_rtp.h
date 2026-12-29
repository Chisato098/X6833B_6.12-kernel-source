/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _FS3001_RTP_H
#define _FS3001_RTP_H

/* Included after the actual bus/programming helpers. Both firmware playback and
 * oscillator measurement use this engine: one writer, no IRQ-side data copies.
 * The caller owns fs->lock; the firmware reference owns the immutable payload.
 */
static bool fs3001_rtp_cancelled(struct fs3001 *fs, u32 generation)
{
	return READ_ONCE(fs->stopping) || !READ_ONCE(fs->hapstream_stop_flag) ||
	       READ_ONCE(fs->playback_generation) != generation ||
	       atomic_read(&fs->exit_in_rtp_loop);
}

static void fs3001_rtp_pause(struct fs3001 *fs, u32 generation)
{
	wait_event_timeout(fs->wait_q, fs3001_rtp_cancelled(fs, generation),
			   max_t(unsigned long, 1, msecs_to_jiffies(1)));
}

static int fs3001_rtp_transfer(struct fs3001 *fs, const u8 *data, size_t length,
				  u32 generation)
{
	const struct i2c_adapter_quirks *quirks = fs->i2c->adapter->quirks;
	unsigned int rate = fs->dts_info.fs3001_play_rtp_srate;
	unsigned int limit = min_t(unsigned int, 1000, fs->ram.base_addr >> 2);
	u64 theory, started = 0, now, overall, progress;
	size_t sent = 0, chunk;
	u8 status, fifo;
	bool begun = false;
	int result, cleanup = 0, ret;

	fs->microsecond = 0;
	WRITE_ONCE(fs->rtp_cnt, 0);
	if (!data || !length || length > FS3001_RTP_MAX_BYTES || rate > 3)
		return -EINVAL;
	if (!fs->ram_init || !limit)
		return -EAGAIN;
	rate = rate == 0 ? 12000 : rate == 1 ? 24000 : 48000;
	result = fs3001_rtp_theory_us(length, rate, &theory);
	if (result || theory > FS3001_OSC_CALI_MAX_LENGTH)
		return result ? result : -EFBIG;
	if (quirks && quirks->max_write_len) {
		if (quirks->max_write_len < 2)
			return -EMSGSIZE;
		limit = min_t(unsigned int, limit, quirks->max_write_len - 1);
	}
	if (fs3001_rtp_cancelled(fs, generation))
		return -ECANCELED;

	mutex_lock(&fs->rtp_lock);
	WRITE_ONCE(fs->rtp_routine_on, 1);
	WRITE_ONCE(fs->rtp_update_flag, -EINPROGRESS);
	WRITE_ONCE(fs->rtp_irq_error, 0);
	WRITE_ONCE(fs->rtp_init, 1);
	pm_qos_enable(fs, true);
	pm_stay_awake(fs->dev);
#define RTP_STEP(operation) do { result = (operation); if (result < 0) goto stop; } while (0)
	RTP_STEP(fs3001_haptic_stop(fs));
	RTP_STEP(fs3001_haptic_set_rtp_aei(fs, false));
	RTP_STEP(fs3001_interrupt_clear(fs));
	RTP_STEP(fs3001_haptic_set_pwm(fs, fs->dts_info.fs3001_play_rtp_srate));
	RTP_STEP(fs3001_haptic_ram_vbat_compensate(fs, false));
	if (!fs->dts_info.fs3001_bypass_system_gain) {
		fs3001_haptic_effect_strength(fs);
		RTP_STEP(fs3001_haptic_set_gain(fs, fs->level));
	}
	RTP_STEP(fs3001_haptic_play_mode(fs, FS3001_HAPTIC_RTP_MODE));
	RTP_STEP(fs3001_haptic_raminit(fs, true));
	RTP_STEP(fs3001_haptic_play_go(fs));
	/* Start and drain deadlines are independent of wall-clock adjustments. */
	now = ktime_get_ns();
	overall = now + (theory + 1500000) * NSEC_PER_USEC;
	progress = now + 500 * NSEC_PER_MSEC;
	for (;;) {
		result = READ_ONCE(fs->rtp_irq_error);
		if (result)
			goto stop;
		if (fs3001_rtp_cancelled(fs, generation)) {
			result = -ECANCELED;
			goto stop;
		}
		now = ktime_get_ns();
		if (now >= overall || now >= progress) {
			result = -ETIMEDOUT;
			goto stop;
		}
		RTP_STEP(fs3001_i2c_read(fs, FS3001_DIGSTAT, &status));
		RTP_STEP(fs3001_i2c_read(fs, FS3001_INTSTATR2, &fifo));
		status >>= 4;
		if (!begun) {
			if (status != FS3001_DIGSTAT_B7_4_OPS_GO) {
				fs3001_rtp_pause(fs, generation);
				continue;
			}
			begun = true;
			progress = now + 800 * NSEC_PER_MSEC;
		}
		if (sent == length) {
			if (status == FS3001_DIGSTAT_B7_4_OPS_OFF || (fifo & BIT(2))) {
				fs->microsecond = div_u64(ktime_get_ns() - started, NSEC_PER_USEC);
				result = 0;
				goto stop;
			}
		} else {
			if (status != FS3001_DIGSTAT_B7_4_OPS_GO) {
				result = -EIO;
				goto stop;
			}
			if (!(fifo & FS3001_INTSTAT2_MASK_B1_AF)) {
				chunk = min_t(size_t, limit, length - sent);
				if (!started)
					started = ktime_get_ns();
				RTP_STEP(fs3001_i2c_writes(fs, FS3001_RTPWDATA, data + sent, chunk));
				sent += chunk;
				WRITE_ONCE(fs->rtp_cnt, sent);
				progress = ktime_get_ns() + 800 * NSEC_PER_MSEC;
				cond_resched();
				continue;
			}
		}
		fs3001_rtp_pause(fs, generation);
	}
stop:
#undef RTP_STEP
#define RTP_CLEAN(operation) do { ret = (operation); if (!cleanup && ret < 0) cleanup = ret; } while (0)
	RTP_CLEAN(fs3001_haptic_raminit(fs, false));
	RTP_CLEAN(fs3001_haptic_stop(fs));
	RTP_CLEAN(fs3001_haptic_set_rtp_aei(fs, false));
	RTP_CLEAN(fs3001_haptic_enable_key(fs, false));
#undef RTP_CLEAN
	if (cleanup) {
		fs->ram_init = 0;
		if (!result)
			result = cleanup;
	}
	if (result)
		fs->microsecond = 0;
	pm_relax(fs->dev);
	pm_qos_enable(fs, false);
	WRITE_ONCE(fs->rtp_init, 0);
	WRITE_ONCE(fs->rtp_update_flag, result);
	WRITE_ONCE(fs->rtp_routine_on, 0);
	mutex_unlock(&fs->rtp_lock);
	return result;
}
#endif
