// SPDX-License-Identifier: GPL-2.0-only
/* Input-core FF effect storage and atomic command publication. No hardware I/O
 * occurs under input_dev.event_lock. Workers own the device and copy requests.
 */
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "fshaptic3001.h"

u32 fs3001_apply_ff_request(struct fs3001 *fs, bool *enabled, bool *led)
{
	unsigned long flags;
	u32 generation;

	spin_lock_irqsave(&fs->producer_lock, flags);
	generation = fs->playback_generation;
	*enabled = fs->state;
	*led = fs->led_request;
	if (*led)
		fs->activate_mode = FS3001_HAPTIC_ACTIVATE_RAM_MODE;
	if (fs->ff_pending) {
		fs->effect_type = fs->ff_request.type;
		fs->effect_id = fs->ff_request.waveform;
		fs->activate_mode = fs->ff_request.mode;
		fs->duration = fs->ff_request.duration;
		fs->play.vmax_mv = fs->ff_request.magnitude;
		fs->level = fs->ff_request.magnitude >= 0x7fff ? 0x80 :
			fs->ff_request.magnitude <= 0x3fff ? 0x1e :
			max_t(unsigned int, 0x1e, (fs->ff_request.magnitude - 16383) / 128);
		if (fs->activate_mode == FS3001_HAPTIC_ACTIVATE_RTP_MODE)
			fs->rtp_file_num = fs->effect_id;
		fs->ff_pending = false;
	}
	spin_unlock_irqrestore(&fs->producer_lock, flags);
	return generation;
}

int fs3001_haptics_upload_effect(struct input_dev *dev, struct ff_effect *effect,
				struct ff_effect *old)
{
	struct fs3001 *fs = input_get_drvdata(dev);
	struct fs3001_ff_effect slot = { .valid = true, .type = effect->type };
	s16 custom[CUSTOM_DATA_LEN];
	unsigned long flags;
	unsigned int duration;
	int result = 0;

	if (READ_ONCE(fs->stopping))
		return -ENODEV;
	if (!READ_ONCE(fs->hapstream_stop_flag) || READ_ONCE(fs->osc_cali_run) ||
	    READ_ONCE(fs->audio_active) || READ_ONCE(fs->audio_stopping) ||
	    READ_ONCE(fs->control_active))
		return -EBUSY;
	if (effect->id < 0 || effect->id >= fs->ff_slot_count)
		return -EINVAL;
	if (effect->replay.delay)
		return -EOPNOTSUPP;
	if (effect->type != FF_CONSTANT && effect->type != FF_PERIODIC)
		return -EINVAL;
	if (effect->type == FF_PERIODIC) {
		if (effect->u.periodic.waveform != FF_CUSTOM ||
		    effect->u.periodic.custom_len < CUSTOM_DATA_LEN)
			return -EINVAL;
		if (copy_from_user(custom, effect->u.periodic.custom_data, sizeof(custom)))
			return -EFAULT;
	}
	/* An upload must not wait behind an eleven-second FIFO transaction. The
	 * binding is immutable, user copies are sleepable, and producer_lock alone
	 * owns the effect slots. Drain these copies before streaming takes over.
	 */
	if (!down_read_trylock(&fs->interface_lock))
		return READ_ONCE(fs->stopping) ? -ENODEV : -EBUSY;
	if (READ_ONCE(fs->stopping)) {
		result = -ENODEV;
		goto out;
	}
	if (!READ_ONCE(fs->hapstream_stop_flag) || READ_ONCE(fs->osc_cali_run) ||
	    READ_ONCE(fs->audio_active) || READ_ONCE(fs->audio_stopping) ||
	    READ_ONCE(fs->control_active)) {
		result = -EBUSY;
		goto out;
	}
	if (effect->type == FF_CONSTANT) {
		slot.mode = FS3001_HAPTIC_ACTIVATE_RAM_LOOP_MODE;
		slot.duration = effect->replay.length;
		slot.waveform = fs->dts_info.fs3001_rtp_id_boundary;
		slot.magnitude = min_t(unsigned int, abs((int)effect->u.constant.level), 0x7fff);
	} else {
		slot.waveform = custom[0];
		if (slot.waveform < 0 || slot.waveform > fs->dts_info.fs3001_rtp_max) {
			result = -EINVAL;
			goto out;
		}
		slot.magnitude = min_t(unsigned int, abs((int)effect->u.periodic.magnitude), 0x7fff);
		if (slot.waveform < fs->dts_info.fs3001_rtp_id_boundary) {
			if (slot.waveform >= fs->effects_count) {
				result = -EINVAL;
				goto out;
			}
			slot.mode = FS3001_HAPTIC_ACTIVATE_RAM_MODE;
			duration = fs->predefined[slot.waveform].play_rate_us / 1000;
		} else {
			if (slot.waveform >= FS3001_RTP_MAX_DEFAULT) {
				result = -EINVAL;
				goto out;
			}
			slot.mode = FS3001_HAPTIC_ACTIVATE_RTP_MODE;
			duration = fs->dts_info.fs3001_rtp_time[slot.waveform];
		}
		custom[1] = duration / 1000;
		custom[2] = duration;
		if (copy_to_user(effect->u.periodic.custom_data, custom, sizeof(custom))) {
			result = -EFAULT;
			goto out;
		}
	}
	/* A failed user copy never replaces an already uploaded effect. Playback
	 * copies its selected slot, so uploading another ID cannot change it.
	 */
	spin_lock_irqsave(&fs->producer_lock, flags);
	if (READ_ONCE(fs->stopping))
		result = -ENODEV;
	else {
		fs->ff_slots[effect->id] = slot;
		if (fs->ff_active_id == effect->id && fs->state) {
			fs->led_request = false;
			fs->ff_request = slot;
			fs->ff_pending = true;
			fs->playback_generation++;
			atomic_set(&fs->exit_in_rtp_loop, 0);
			wake_up_all(&fs->wait_q);
			queue_work(fs->work_queue, &fs->long_vibrate_work);
		}
	}
	spin_unlock_irqrestore(&fs->producer_lock, flags);
out:
	up_read(&fs->interface_lock);
	return result;
}

int fs3001_haptics_playback(struct input_dev *dev, int id, int value)
{
	struct fs3001 *fs = input_get_drvdata(dev);
	unsigned long flags;
	int result = 0;

	spin_lock_irqsave(&fs->producer_lock, flags);
	if (READ_ONCE(fs->stopping)) {
		result = -ENODEV;
		goto out;
	}
	if (!READ_ONCE(fs->hapstream_stop_flag) || READ_ONCE(fs->osc_cali_run) ||
	    READ_ONCE(fs->audio_active) || READ_ONCE(fs->audio_stopping) ||
	    fs->control_active) {
		result = -EBUSY;
		goto out;
	}
	if (value > 0 && (!READ_ONCE(fs->hardware_ready) || !READ_ONCE(fs->ram_init))) {
		result = -EAGAIN;
		goto out;
	}
	if (id < 0 || id >= fs->ff_slot_count || !fs->ff_slots[id].valid) {
		result = value > 0 ? -EINVAL : 0;
		goto out;
	}
	if (value <= 0 && fs->ff_active_id != id)
		goto out;
	fs->ff_request = fs->ff_slots[id];
	fs->led_request = false;
	fs->ff_pending = true;
	fs->ff_active_id = value > 0 ? id : -1;
	fs->state = value > 0;
	fs->playback_generation++;
	WRITE_ONCE(fs->rtp_irq_error, 0);
	atomic_set(&fs->exit_in_rtp_loop, value <= 0);
	wake_up_all(&fs->wait_q);
	queue_work(fs->work_queue, &fs->long_vibrate_work);
out:
	spin_unlock_irqrestore(&fs->producer_lock, flags);
	return result;
}

int fs3001_haptics_erase(struct input_dev *dev, int id)
{
	struct fs3001 *fs = input_get_drvdata(dev);
	unsigned long flags;
	/* Close/flush must release the input-core owner even while another
	 * producer owns the hardware. Otherwise it retains a dead file owner.
	 */
	if (id < 0 || id >= fs->ff_slot_count)
		return -EINVAL;
	spin_lock_irqsave(&fs->producer_lock, flags);
	if (fs->ff_active_id == id) {
		fs->ff_active_id = -1;
		fs->ff_pending = false;
		fs->state = 0;
		fs->playback_generation++;
		atomic_set(&fs->exit_in_rtp_loop, 1);
		wake_up_all(&fs->wait_q);
		if (!READ_ONCE(fs->stopping) && READ_ONCE(fs->hapstream_stop_flag) &&
		    !READ_ONCE(fs->osc_cali_run))
			queue_work(fs->work_queue, &fs->long_vibrate_work);
	}
	memset(&fs->ff_slots[id], 0, sizeof(fs->ff_slots[id]));
	spin_unlock_irqrestore(&fs->producer_lock, flags);
	return 0;
}

void fs3001_haptics_set_gain(struct input_dev *dev, u16 gain)
{
	struct fs3001 *fs = input_get_drvdata(dev);
	unsigned long flags;

	spin_lock_irqsave(&fs->producer_lock, flags);
	if (!READ_ONCE(fs->stopping) && READ_ONCE(fs->hapstream_stop_flag) &&
	    !READ_ONCE(fs->osc_cali_run) && !READ_ONCE(fs->audio_active) &&
	    !READ_ONCE(fs->audio_stopping) && !fs->control_active &&
	    READ_ONCE(fs->hardware_ready)) {
		fs->new_gain = gain;
		queue_work(fs->work_queue, &fs->set_gain_work);
	}
	spin_unlock_irqrestore(&fs->producer_lock, flags);
}
