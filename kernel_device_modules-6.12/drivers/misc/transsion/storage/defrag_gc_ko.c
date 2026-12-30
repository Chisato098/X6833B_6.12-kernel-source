// SPDX-License-Identifier: GPL-2.0-only
/* Coordinate device GC with completed F2FS cleaning and discard on /data. */
#include <linux/bio.h>
#include <linux/blkdev.h>
#include <linux/fs.h>
#include <linux/magic.h>
#include <linux/module.h>
#include <linux/namei.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/statfs.h>
#include <linux/suspend.h>
#include <linux/tracepoint.h>
#include <trace/events/block.h>
#include "mtk_disp_notify.h"
#include "tranlog.h"
#include "x6833b_gc.h"

#define GC_EVENT_ID 364660000001LL
#define GC_INTERVAL HZ
#define GC_TIMEOUT (300 * HZ)

enum gc_phase { IDLE, CLEANING, DISCARD, PENDING, ACTIVE, FINISHED };
static DEFINE_SPINLOCK(state_lock);
static enum gc_phase phase;
static unsigned long deadline;
static dev_t volume;
static bool eligible, off, suspended, exiting;
static unsigned int epoch;
static struct proc_dir_entry *entry;
static void gc_work(struct work_struct *unused);
static DECLARE_DELAYED_WORK(maintenance, gc_work);

/* All calls into the controller finish before unbind returns. */
static DEFINE_MUTEX(service_lock);
static const struct x6833b_gc_ops *provider;
static bool started;
static unsigned int runs, percent_used;
static u8 lifetime;

static bool allowed(const char *args)
{
	const char *p = args;
	int nibble;

	if (!args)
		return true;
	while ((p = strstr(p, "sfi=0x"))) {
		if (p == args || p[-1] == ' ') {
			if (strcspn(p, "\n\t ") < 11)
				return false;
			nibble = hex_to_bin(p[10]);
			return nibble >= 0 && (nibble & 3) != 1;
		}
		p += 6;
	}
	return true;
}

static void record_run(u32 status)
{
	struct tranlog_msg *msg;
	char value[64];

	runs++;
	if (!is_tid_enable(GC_EVENT_ID))
		return;
	msg = alloc_msg();
	if (!msg)
		return;
	scnprintf(value, sizeof(value), "%u-%u-%u-%u", runs, status, lifetime, percent_used);
	if (!msg_put_string(&msg, "tran_defrag_gc", value))
		submit_msg(&msg, 1, GC_EVENT_ID, "defrag_gc");
	free_msg(&msg);
}

static bool data_matches(dev_t candidate)
{
	struct kstatfs stats;
	struct path path;
	struct super_block *sb;
	bool valid;

#ifdef X6833B_GC_TEST
	if (candidate == MKDEV(1, 1)) {
		percent_used = 63;
		return true;
	}
#endif
	if (kern_path("/data", LOOKUP_DIRECTORY, &path))
		return false;
	sb = path.dentry->d_sb;
	valid = sb->s_magic == F2FS_SUPER_MAGIC && sb->s_dev == candidate &&
		!sb_rdonly(sb) && !vfs_statfs(&path, &stats) && stats.f_blocks &&
		stats.f_bfree <= stats.f_blocks;
	if (valid)
		percent_used = 100 - div64_u64(stats.f_bfree * 100, stats.f_blocks);
	path_put(&path);
	return valid;
}

static void finish_gc(void)
{
	lockdep_assert_held(&service_lock);
	if (started) {
		if (provider->stop())
			pr_warn_ratelimited("defrag_gc: device stop unavailable\n");
		started = false;
	}
}

static int controller_available(struct platform_device *pdev)
{
	const struct x6833b_gc_ops *ops = dev_get_platdata(&pdev->dev);
	int ret = 0;

	if (pdev->dev.of_node || !ops || !ops->start || !ops->stop || !ops->status)
		return -ENODEV;
	mutex_lock(&service_lock);
	if (provider)
		ret = -EBUSY;
	else
		provider = ops;
	mutex_unlock(&service_lock);
	return ret;
}

static void controller_removed(struct platform_device *pdev)
{
	unsigned long flags;

	mutex_lock(&service_lock);
	spin_lock_irqsave(&state_lock, flags);
	epoch++;
	phase = IDLE;
	spin_unlock_irqrestore(&state_lock, flags);
	finish_gc();
	provider = NULL;
	mutex_unlock(&service_lock);
}

static struct platform_driver maintenance_driver = {
	.probe = controller_available,
	.remove = controller_removed,
	.driver = {
		.name = X6833B_GC_SERVICE,
		.suppress_bind_attrs = true,
	},
};

static void gc_work(struct work_struct *unused)
{
	unsigned long flags;
	unsigned int gen;
	enum gc_phase state;
	dev_t candidate;
	u32 status = 0;
	int ret = -ECANCELED;
	bool valid;

	mutex_lock(&service_lock);
	spin_lock_irqsave(&state_lock, flags);
	gen = epoch;
	state = phase;
	candidate = volume;
	valid = provider && off && !suspended && !exiting && time_before(jiffies, deadline);
	spin_unlock_irqrestore(&state_lock, flags);
	if (state != ACTIVE)
		finish_gc();
	if (valid && state == PENDING && data_matches(candidate)) {
		spin_lock_irqsave(&state_lock, flags);
		valid = gen == epoch && phase == PENDING;
		spin_unlock_irqrestore(&state_lock, flags);
		if (valid) {
			ret = provider->start(&lifetime);
			started = !ret;
		}
	} else if (valid && state == ACTIVE && started) {
		ret = provider->status(&status);
		if (!ret && !status) {
			started = false;
			record_run(status);
			ret = -ENODATA;
		}
	}
	spin_lock_irqsave(&state_lock, flags);
	if (epoch == gen && !exiting && !suspended && off &&
	    (state == PENDING || state == ACTIVE)) {
		if (!ret) {
			phase = ACTIVE;
			mod_delayed_work(system_freezable_wq, &maintenance, GC_INTERVAL);
		} else {
			phase = FINISHED;
		}
	} else {
		ret = -ECANCELED;
	}
	spin_unlock_irqrestore(&state_lock, flags);
	if (ret)
		finish_gc();
	mutex_unlock(&service_lock);
}

static void screen_state(bool powerdown)
{
	unsigned long flags;

	spin_lock_irqsave(&state_lock, flags);
	if (!exiting && !suspended && powerdown != off) {
		off = powerdown;
		epoch++;
		phase = off && eligible && !suspended ? CLEANING : IDLE;
		deadline = jiffies + GC_TIMEOUT;
		volume = 0;
		/* Never wait for storage on the DSI panel's notification path. */
		if (!off)
			mod_delayed_work(system_freezable_wq, &maintenance, 0);
	}
	spin_unlock_irqrestore(&state_lock, flags);
}

static int display_event(struct notifier_block *nb, unsigned long event, void *data)
{
	int blank;

	if (!data)
		return NOTIFY_DONE;
	blank = *(int *)data;
	if (blank == MTK_DISP_BLANK_UNBLANK &&
	    (event == MTK_DISP_EARLY_EVENT_BLANK || event == MTK_DISP_EVENT_BLANK))
		screen_state(false);
	else if (blank == MTK_DISP_BLANK_POWERDOWN && event == MTK_DISP_EVENT_BLANK)
		screen_state(true);
	return NOTIFY_OK;
}
static struct notifier_block display_nb = { .notifier_call = display_event };

static int pm_event(struct notifier_block *nb, unsigned long action, void *unused)
{
	unsigned long flags;
	bool freeze;

	switch (action) {
	case PM_SUSPEND_PREPARE:
	case PM_HIBERNATION_PREPARE:
	case PM_RESTORE_PREPARE:
		freeze = true;
		break;
	case PM_POST_SUSPEND:
	case PM_POST_HIBERNATION:
	case PM_POST_RESTORE:
		freeze = false;
		break;
	default:
		return NOTIFY_DONE;
	}
	spin_lock_irqsave(&state_lock, flags);
	suspended = freeze;
	epoch++;
	phase = IDLE;
	off = false;
	spin_unlock_irqrestore(&state_lock, flags);
	if (freeze) {
		cancel_delayed_work_sync(&maintenance);
		mutex_lock(&service_lock);
		finish_gc();
		mutex_unlock(&service_lock);
	}
	return NOTIFY_OK;
}
static struct notifier_block pm_nb = { .notifier_call = pm_event, .priority = 10 };

static void cleaned(dev_t dev, int ret, int freed)
{
	unsigned long flags;

	if (ret || freed <= 0)
		return;
	spin_lock_irqsave(&state_lock, flags);
	if (phase == CLEANING && time_before(jiffies, deadline)) {
		phase = DISCARD;
		volume = dev;
	}
	spin_unlock_irqrestore(&state_lock, flags);
}

static void discarded(dev_t dev, int error)
{
	unsigned long flags;

	spin_lock_irqsave(&state_lock, flags);
	if (dev == volume && (phase == DISCARD || phase == PENDING)) {
		if (error || time_after_eq(jiffies, deadline)) {
			epoch++;
			phase = FINISHED;
		} else {
			epoch++;
			phase = PENDING;
			mod_delayed_work(system_freezable_wq, &maintenance, GC_INTERVAL);
		}
	}
	spin_unlock_irqrestore(&state_lock, flags);
}

static void gc_end(void *private, struct super_block *sb, int ret, int freed, int sections,
		   long long nodes, long long dents, long long meta, unsigned int free_sec,
		   unsigned int free_seg, int reserved, unsigned int prefree)
{
	if (READ_ONCE(phase) == CLEANING && sb->s_bdev)
		cleaned(sb->s_bdev->bd_dev, ret, freed);
}

static void bio_end(void *private, struct request_queue *q, struct bio *bio)
{
	if (bio_op(bio) == REQ_OP_DISCARD && bio->bi_bdev)
		discarded(bio->bi_bdev->bd_dev, bio->bi_status);
}

/* blk-mq clears BIO_TRACE_COMPLETION after tracing the request. Stacking
 * drivers can still complete their upper bio through bio_endio().
 */
static void request_end(void *private, struct request *rq, blk_status_t status,
			unsigned int bytes)
{
	if (req_op(rq) != REQ_OP_DISCARD || !rq->bio || !rq->bio->bi_bdev)
		return;
	if (status || (bytes && bytes == blk_rq_bytes(rq)))
		discarded(rq->bio->bi_bdev->bd_dev, status);
}

static struct tracepoint *gc_tp, *bio_tp;

static void find_event(struct tracepoint *tp, void *unused)
{
	if (!strcmp(tp->name, "f2fs_gc_end"))
		gc_tp = tp;
	else if (!strcmp(tp->name, "block_bio_complete"))
		bio_tp = tp;
}

static int show_status(struct seq_file *seq, void *unused)
{
	u32 status;
	int ret;

	mutex_lock(&service_lock);
	ret = provider ? provider->status(&status) : -ENODEV;
	mutex_unlock(&service_lock);
	seq_puts(seq, !ret && status ? "on\n" : "off\n");
	return 0;
}

#ifdef X6833B_GC_TEST
#include "gc_events.h"
#endif

static void withdraw(void)
{
	unsigned long flags;

	spin_lock_irqsave(&state_lock, flags);
	exiting = true;
	phase = IDLE;
	epoch++;
	spin_unlock_irqrestore(&state_lock, flags);
	cancel_delayed_work_sync(&maintenance);
	mutex_lock(&service_lock);
	finish_gc();
	mutex_unlock(&service_lock);
	platform_driver_unregister(&maintenance_driver);
}

static int __init defrag_init(void)
{
	const char *args = NULL;
	int ret;

#ifdef X6833B_GC_TEST
	if (!of_machine_is_compatible("linux,dummy-virt"))
		return -ENODEV;
#endif
	if (of_chosen)
		of_property_read_string(of_chosen, "bootargs", &args);
	eligible = allowed(args);
	for_each_kernel_tracepoint(find_event, NULL);
	if (!gc_tp || !bio_tp)
		return -ENOENT;
	ret = platform_driver_register(&maintenance_driver);
	if (ret)
		return ret;
	ret = tracepoint_probe_register(gc_tp, gc_end, NULL);
	if (ret)
		goto remove_driver;
	ret = tracepoint_probe_register(bio_tp, bio_end, NULL);
	if (ret)
		goto remove_gc;
	ret = register_trace_block_rq_complete(request_end, NULL);
	if (ret)
		goto remove_bio;
	ret = register_pm_notifier(&pm_nb);
	if (ret)
		goto remove_request;
	ret = mtk_disp_notifier_register("defrag_gc", &display_nb);
	if (ret)
		goto remove_pm;
	entry = proc_create_single("defrag_gc_status", 0444, NULL, show_status);
	if (entry)
		return 0;
	ret = -ENOMEM;
	mtk_disp_notifier_unregister(&display_nb);
remove_pm:
	unregister_pm_notifier(&pm_nb);
remove_request:
	unregister_trace_block_rq_complete(request_end, NULL);
remove_bio:
	tracepoint_probe_unregister(bio_tp, bio_end, NULL);
remove_gc:
	tracepoint_probe_unregister(gc_tp, gc_end, NULL);
	tracepoint_synchronize_unregister();
remove_driver:
	withdraw();
	return ret;
}
module_init(defrag_init);

static void __exit defrag_exit(void)
{
	proc_remove(entry);
	mtk_disp_notifier_unregister(&display_nb);
	unregister_pm_notifier(&pm_nb);
	unregister_trace_block_rq_complete(request_end, NULL);
	tracepoint_probe_unregister(bio_tp, bio_end, NULL);
	tracepoint_probe_unregister(gc_tp, gc_end, NULL);
	tracepoint_synchronize_unregister();
	withdraw();
}
module_exit(defrag_exit);
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS(VFS_internal_I_am_really_a_filesystem_and_am_NOT_a_driver);
MODULE_DESCRIPTION("X6833B screen-off F2FS and UFS maintenance coordinator");
