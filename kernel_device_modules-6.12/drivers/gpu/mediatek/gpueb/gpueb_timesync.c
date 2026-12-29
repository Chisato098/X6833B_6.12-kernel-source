// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2019 MediaTek Inc.
 */

#include <linux/clocksource.h>
#include <linux/sched/clock.h>
#include <linux/suspend.h>
#include <linux/timex.h>
#include <linux/types.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <asm/arch_timer.h>
#include <asm/timex.h>
#include <linux/soc/mediatek/mtk-mbox.h>
#include "gpueb_timesync.h"
#include "gpueb_ipi.h"
#include "gpueb_helper.h"
#include "ghpm_wrapper.h"
#include "gpueb_common.h"

#define TIMESYNC_TAG	"[GPUEB_TS]"

#define TIMESYNC_HEADER_FREEZE_OFS (31)
#define TIMESYNC_HEADER_FREEZE     (1 << TIMESYNC_HEADER_FREEZE_OFS)

#define TIMESYNC_FLAG_SYNC         (1 << 0)
#define TIMESYNC_FLAG_ASYNC        (1 << 1)
#define TIMESYNC_FLAG_FREEZE       (1 << 2)
#define TIMESYNC_FLAG_UNFREEZE     (1 << 3)

/* sched_clock wrap time is 4398 seconds for arm arch timer
 * applying a period less than it for tinysys timesync
 */
#define TIMESYNC_WRAP_TIME         (4000*NSEC_PER_SEC)

/*
 * Shared MBOX: AP write, GPUEB read
 * Unit for each offset: 4 bytes
 */
#define GPUEB_TS_MBOX_TICK_H               (g_gpueb_ts_mbox_offset_base + 0)
#define GPUEB_TS_MBOX_TICK_L               (g_gpueb_ts_mbox_offset_base + 1)
#define GPUEB_TS_MBOX_TS_H                 (g_gpueb_ts_mbox_offset_base + 2)
#define GPUEB_TS_MBOX_TS_L                 (g_gpueb_ts_mbox_offset_base + 3)
#define GPUEB_TS_MBOX_DEBUG_TS_H           (g_gpueb_ts_mbox_offset_base + 4)
#define GPUEB_TS_MBOX_DEBUG_TS_L           (g_gpueb_ts_mbox_offset_base + 5)

/* Offsets are slots, but the mailbox copy length is in bytes. */
#define gpueb_ts_write(id, val) \
	mtk_mbox_write(&gpueb_mboxdev, g_gpueb_ts_mbox, id, &(val), sizeof(val))

struct timesync_context_t {
	spinlock_t lock;
	struct work_struct work;
	ktime_t wrap_kt;
	u8 enabled;
	u64 base_tick;
	u64 base_ts;
};

static struct workqueue_struct *timesync_workqueue;
static struct timesync_context_t timesync_ctx = {
	.lock = __SPIN_LOCK_UNLOCKED(timesync_ctx.lock),
};
static DEFINE_MUTEX(timesync_lifecycle_lock);
static struct device *timesync_owner;
static bool timesync_suspended;
static struct timecounter timesync_counter;
static struct hrtimer timesync_refresh_timer;
static u8 gpueb_base_ver;
static u64 latest_tick, latest_ts;
static int latest_freeze;
static int need_sync;
static unsigned int g_gpueb_ts_mbox;
static unsigned int g_gpueb_ts_mbox_offset_base;
static u32 timesync_max_ver;
static u32 timesync_header_ver_ofs;
static u32 timesync_header_ver_mask;

static int arch_counter_get_width(void)
{
	u64 min_cycles = (40ULL * 365 * 24 * 3600) * arch_timer_get_cntfrq();

	/* guarantee the returned width is within the valid range */
	return clamp_val(ilog2(min_cycles - 1) + 1, 56, 64);
}

static int gpueb_ts_update(int suspended, u64 tick, u64 ts)
{
	u32 header, val;
	int ret;

	gpueb_base_ver = (gpueb_base_ver + 1)%(timesync_max_ver+1);

	/* make header: freeze and version */
	header = suspended ? TIMESYNC_HEADER_FREEZE : 0;

	header |= ((gpueb_base_ver << timesync_header_ver_ofs) &
		timesync_header_ver_mask);

	/* update tick, h -> l */
	val = (tick >> 32) & 0xFFFFFFFF;
	val |= header;
	ret = gpueb_ts_write(GPUEB_TS_MBOX_TICK_H, val);
	if (ret)
		goto failed;

	/* fix update sequence to promise atomicity */
	mb();

	val = tick & 0xFFFFFFFF;
	ret = gpueb_ts_write(GPUEB_TS_MBOX_TICK_L, val);
	if (ret)
		goto failed;

	/* fix update sequence to promise atomicity */
	mb();

	/* update ts, l -> h */
	val = ts & 0xFFFFFFFF;
	ret = gpueb_ts_write(GPUEB_TS_MBOX_TS_L, val);
	if (ret)
		goto failed;

	/* fix update sequence to promise atomicity */
	mb();

	val = (ts >> 32) & 0xFFFFFFFF;
	val |= header;
	ret = gpueb_ts_write(GPUEB_TS_MBOX_TS_H, val);
	if (ret)
		goto failed;

	/* fix update sequence to promise atomicity */
	mb();
	return 0;
failed:
	/* The supplier also has positive non-success statuses. Do not let those
	 * escape as successful probe/PM results, or commit the remaining words.
	 */
	return ret < 0 ? ret : -EIO;
}

void gpueb_timesync_update(void)
{
	unsigned long irq_flags = 0;

	/* This export can be called before probe or after devres cleanup. */
	spin_lock_irqsave(&timesync_ctx.lock, irq_flags);
	if (timesync_ctx.enabled && need_sync) {
		/* Keep the complete snapshot pending after any partial/uncertain
		 * write. A retry starts at the first word with a new header version.
		 */
		need_sync = !!gpueb_ts_update(latest_freeze, latest_tick, latest_ts);
	}
	spin_unlock_irqrestore(&timesync_ctx.lock, irq_flags);
}
EXPORT_SYMBOL(gpueb_timesync_update);

static u64 timesync_tick_read(const struct cyclecounter *cc)
{
	return arch_timer_read_counter();
}

/* Reprobe/resume may update this object after module read-only setup. */
static struct cyclecounter timesync_cc = {
	.read	= timesync_tick_read
};

static int timesync_sync_base_internal(unsigned int flag)
{
	u64 tick, ts;
	unsigned long irq_flags = 0;
	int freeze, ret = 0;

	spin_lock_irqsave(&timesync_ctx.lock, irq_flags);
	if (!timesync_ctx.enabled ||
	    (timesync_suspended && !(flag & TIMESYNC_FLAG_FREEZE))) {
		spin_unlock_irqrestore(&timesync_ctx.lock, irq_flags);
		return 0;
	}

	ts = timecounter_read(&timesync_counter);
	tick = timesync_counter.cycle_last;

	timesync_ctx.base_tick = tick;
	timesync_ctx.base_ts = ts;

	freeze = (flag & TIMESYNC_FLAG_FREEZE) ? 1 : 0;

	/* store latest values, sync with gpueb when pwr on */
	latest_ts = ts;
	latest_tick = tick;
	latest_freeze = freeze;

	/* sync with gpueb */
	need_sync = true;
	if (!g_ghpm_support) {
		ret = gpueb_ts_update(freeze, tick, ts);
		need_sync = !!ret;
	}

	spin_unlock_irqrestore(&timesync_ctx.lock, irq_flags);

	gpueb_log_i(GPUEB_TAG, "%s update base: ts=%llu, tick=0x%llx, fz=%d, ver=%d",
		TIMESYNC_TAG, ts, tick, freeze, gpueb_base_ver);
	return ret;
}

static int timesync_sync_base(unsigned int flag)
{
	unsigned long flags;

	if (flag & TIMESYNC_FLAG_ASYNC) {
		spin_lock_irqsave(&timesync_ctx.lock, flags);
		if (timesync_ctx.enabled && !timesync_suspended)
			queue_work(timesync_workqueue, &timesync_ctx.work);
		spin_unlock_irqrestore(&timesync_ctx.lock, flags);
		return 0;
	} else {
		return timesync_sync_base_internal(flag);
	}
}

static enum hrtimer_restart timesync_refresh(struct hrtimer *hrt)
{
	unsigned long flags;
	enum hrtimer_restart restart = HRTIMER_NORESTART;

	spin_lock_irqsave(&timesync_ctx.lock, flags);
	if (timesync_ctx.enabled && !timesync_suspended) {
		hrtimer_forward_now(hrt, timesync_ctx.wrap_kt);
		queue_work(timesync_workqueue, &timesync_ctx.work);
		restart = HRTIMER_RESTART;
	}
	spin_unlock_irqrestore(&timesync_ctx.lock, flags);
	return restart;
}

static void timesync_ws(struct work_struct *ws)
{
	timesync_sync_base(TIMESYNC_FLAG_SYNC);
}

static int timesync_layout(unsigned int *mbox, unsigned int *offset)
{
	struct mtk_mbox_pin_send *pin;
	struct mtk_mbox_info *info;
	unsigned int i, ts = gpueb_get_ts_mbox();
	int id = gpueb_get_send_PIN_ID_by_name("IPI_ID_TIMER");
	int off = gpueb_get_send_PIN_offset_by_name("IPI_ID_TIMER");

	if (id < 0)
		return id;
	if (off < 0)
		return off;
	if (get_gpueb_slot_size() != MBOX_SLOT_SIZE || !gpueb_mbox_info ||
	    !gpueb_mbox_pin_send || ts >= gpueb_mboxdev.count)
		return -EINVAL;
	for (i = 0; i < gpueb_mboxdev.send_count; i++) {
		pin = &gpueb_mbox_pin_send[i];
		if (pin->chan_id != id)
			continue;
		info = &gpueb_mbox_info[ts];
		/* The update protocol writes four words; a pin must own all four.
		 * Use the actual probed mailbox extent, not only the DT slot count.
		 */
		if (pin->mbox != ts || pin->offset != off || pin->msg_size < 4 ||
		    off > info->slot || pin->msg_size > info->slot - off)
			return -ERANGE;
		if (!info->enable || IS_ERR_OR_NULL(info->base))
			return -ENODEV;
		*mbox = ts;
		*offset = off;
		return 0;
	}
	return -ENOENT;
}

/* Called under the lifecycle mutex. Disable atomic exporters first, then drain
 * producers without holding the spinlock they need. Devres invokes this before
 * the parent's older mailbox mappings can be reclaimed.
 */
static void timesync_stop_locked(void)
{
	unsigned long flags;

	spin_lock_irqsave(&timesync_ctx.lock, flags);
	timesync_ctx.enabled = 0;
	need_sync = false;
	spin_unlock_irqrestore(&timesync_ctx.lock, flags);
	hrtimer_cancel(&timesync_refresh_timer);
	cancel_work_sync(&timesync_ctx.work);
	destroy_workqueue(timesync_workqueue);
	timesync_workqueue = NULL;
	timesync_owner = NULL;
	timesync_suspended = false;
}

static void gpueb_timesync_release(void *data)
{
	mutex_lock(&timesync_lifecycle_lock);
	if (timesync_owner == data)
		timesync_stop_locked();
	mutex_unlock(&timesync_lifecycle_lock);
}

int gpueb_timesync_init(struct platform_device *pdev)
{
	unsigned long flags;
	unsigned int mbox, offset;
	int ret;

	if (!pdev)
		return -EINVAL;
	mutex_lock(&timesync_lifecycle_lock);
	if (timesync_owner) {
		ret = -EBUSY;
		goto out;
	}
	ret = timesync_layout(&mbox, &offset);
	if (ret)
		goto out;
	if (!arch_timer_get_cntfrq()) {
		ret = -EINVAL;
		goto out;
	}

	timesync_workqueue = create_workqueue("gpueb_ts_wq");
	if (!timesync_workqueue) {
		gpueb_log_i(GPUEB_TAG, "workqueue create failed");
		ret = -ENOMEM;
		goto out;
	}

	INIT_WORK(&(timesync_ctx.work), timesync_ws);

	if (arch_timer_get_cntfrq() == 1000000000) {
		/* Counter frequency: 1,000,000,000 (1GHz)
		 * A 1GHz counter requires a 61-bit mask. To prevent losing a bit in the counter,
		 * we need to adjust the max version and version offset.
		 */
		timesync_max_ver = 0x3;
		timesync_header_ver_ofs = 29;
	} else {
		/* Legacy counter frequency: 13,000,000 */
		timesync_max_ver = 0x7;
		timesync_header_ver_ofs = 28;
	}
	timesync_header_ver_mask = timesync_max_ver << timesync_header_ver_ofs;

	timesync_cc.mask = CLOCKSOURCE_MASK(arch_counter_get_width());

	/* init cyclecounter mult and shift as sched_clock */
	clocks_calc_mult_shift(&timesync_cc.mult, &timesync_cc.shift,
				arch_timer_get_cntfrq(), NSEC_PER_SEC, 3600);

	timesync_ctx.wrap_kt = ns_to_ktime(TIMESYNC_WRAP_TIME);

	/* Init time counter:
	 * start_time: current sched_clock
	 * read: arch timer counter
	 */
	timecounter_init(&timesync_counter, &timesync_cc, sched_clock());

	hrtimer_init(&timesync_refresh_timer,
				CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	timesync_refresh_timer.function = timesync_refresh;
	timesync_owner = &pdev->dev;
	ret = devm_add_action(&pdev->dev, gpueb_timesync_release, &pdev->dev);
	if (ret) {
		timesync_stop_locked();
		goto out;
	}

	gpueb_log_i(GPUEB_TAG, "%s ts: cycle_last %lld, time_base:%lld, wrap:%lld, mask:0x%llx, max_ver:%d",
		TIMESYNC_TAG, timesync_counter.cycle_last,
		timesync_counter.nsec, timesync_ctx.wrap_kt, timesync_cc.mask, timesync_max_ver);

	spin_lock_irqsave(&timesync_ctx.lock, flags);
	g_gpueb_ts_mbox = mbox;
	g_gpueb_ts_mbox_offset_base = offset;
	gpueb_base_ver = 0;
	need_sync = false;
	timesync_suspended = false;
	timesync_ctx.enabled = 1;
	spin_unlock_irqrestore(&timesync_ctx.lock, flags);

	ret = timesync_sync_base(TIMESYNC_FLAG_SYNC);
	if (ret) {
		devm_remove_action(&pdev->dev, gpueb_timesync_release, &pdev->dev);
		timesync_stop_locked();
		goto out;
	}
	hrtimer_start(&timesync_refresh_timer, timesync_ctx.wrap_kt, HRTIMER_MODE_REL);
	ret = 0;
out:
	mutex_unlock(&timesync_lifecycle_lock);
	return ret;
}

int gpueb_timesync_suspend(void)
{
	unsigned long flags;
	int ret = 0;

	mutex_lock(&timesync_lifecycle_lock);
	if (!timesync_owner || timesync_suspended)
		goto out;
	spin_lock_irqsave(&timesync_ctx.lock, flags);
	timesync_suspended = true;
	spin_unlock_irqrestore(&timesync_ctx.lock, flags);
	hrtimer_cancel(&timesync_refresh_timer);
	cancel_work_sync(&timesync_ctx.work);

	/* snchronize new sched_clock base to co-processors */
	ret = timesync_sync_base(TIMESYNC_FLAG_SYNC |
		TIMESYNC_FLAG_FREEZE);
	if (ret) {
		/* A failed device suspend is not guaranteed a resume callback.
		 * Restore active refresh and attempt to undo a partial freeze. Keep
		 * the original failure; an unsuccessful undo stays pending as well.
		 */
		spin_lock_irqsave(&timesync_ctx.lock, flags);
		timesync_suspended = false;
		spin_unlock_irqrestore(&timesync_ctx.lock, flags);
		timesync_sync_base(TIMESYNC_FLAG_SYNC | TIMESYNC_FLAG_UNFREEZE);
		hrtimer_start(&timesync_refresh_timer, timesync_ctx.wrap_kt, HRTIMER_MODE_REL);
	}
out:
	mutex_unlock(&timesync_lifecycle_lock);
	return ret;
}

int gpueb_timesync_resume(void)
{
	unsigned long flags;
	int ret = 0;

	mutex_lock(&timesync_lifecycle_lock);
	if (!timesync_owner || !timesync_suspended)
		goto out;
	/* re-init timecounter because sched_clock will be stopped during
	 * suspend but arch timer counter is not, so we need to update
	 *  start time after resume
	 */
	spin_lock_irqsave(&timesync_ctx.lock, flags);
	timecounter_init(&timesync_counter, &timesync_cc, sched_clock());
	timesync_suspended = false;
	spin_unlock_irqrestore(&timesync_ctx.lock, flags);

	/* snchronize new sched_clock base to co-processors */
	ret = timesync_sync_base(TIMESYNC_FLAG_SYNC |
		TIMESYNC_FLAG_UNFREEZE);
	/* Resume errors are reported, but do not strand the device without a
	 * refresh source: any uncommitted snapshot is retained for retry.
	 */
	hrtimer_start(&timesync_refresh_timer, timesync_ctx.wrap_kt, HRTIMER_MODE_REL);
out:
	mutex_unlock(&timesync_lifecycle_lock);
	return ret;
}

