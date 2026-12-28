// SPDX-License-Identifier: GPL-2.0-only
/* X6833B asynchronous slab reclaim, adapted to the 6.12 hook contract.
 * Unlike the old binary, direct reclaim is never bypassed. A busy or stopping
 * worker also leaves synchronous reclaim intact. Every queued memcg is pinned.
 */
#include <linux/freezer.h>
#include <linux/kthread.h>
#include <linux/memcontrol.h>
#include <linux/module.h>
#include <linux/sched/mm.h>
#include <linux/slab.h>
#include <linux/swap.h>
#include <linux/tracepoint.h>
#include <linux/wait.h>
#include <trace/hooks/vmscan.h>
#include "tranlog.h"

/* GPL export in this ACK; no private struct layout or 5.10 offset is reused. */
extern unsigned long shrink_slab(gfp_t mask, int nid, struct mem_cgroup *memcg,
				int priority);

#define CLOUD_ID "1003000014"
#define CLOUD_KEY "kswapd_shrink"

enum slabd_state { SLABD_IDLE, SLABD_PENDING, SLABD_RUNNING };

static bool enabled = true;
module_param(enabled, bool, 0600);
MODULE_PARM_DESC(enabled, "Defer background kswapd slab reclaim; direct reclaim stays synchronous");
static DEFINE_SPINLOCK(request_lock);
static DECLARE_WAIT_QUEUE_HEAD(request_wait);
static struct task_struct *worker;
static bool accepting;
static enum slabd_state state;
static struct {
	gfp_t mask;
	int nid;
	int priority;
	struct mem_cgroup *memcg;
} request;

static atomic64_t queued = ATOMIC64_INIT(0);
static atomic64_t completed = ATOMIC64_INIT(0);
static atomic64_t synchronous_fallbacks = ATOMIC64_INIT(0);
static atomic64_t reclaimed = ATOMIC64_INIT(0);

static int show_count(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf, "%lld\n", atomic64_read(kp->arg));
}

static const struct kernel_param_ops count_ops = { .get = show_count };
module_param_cb(queued, &count_ops, &queued, 0444);
module_param_cb(completed, &count_ops, &completed, 0444);
module_param_cb(synchronous_fallbacks, &count_ops, &synchronous_fallbacks, 0444);
module_param_cb(reclaimed, &count_ops, &reclaimed, 0444);

static void defer_slab(void *data, gfp_t mask, int nid,
		       struct mem_cgroup *memcg, int priority, bool *bypass)
{
	unsigned long flags;

	if (*bypass || !READ_ONCE(enabled) || !(current->flags & PF_KSWAPD))
		return;
	spin_lock_irqsave(&request_lock, flags);
	if (!accepting || state != SLABD_IDLE ||
	    (memcg && !mem_cgroup_tryget_online(memcg))) {
		atomic64_inc(&synchronous_fallbacks);
		spin_unlock_irqrestore(&request_lock, flags);
		return;
	}
	request.mask = mask;
	request.nid = nid;
	request.priority = priority;
	request.memcg = memcg;
	state = SLABD_PENDING;
	atomic64_inc(&queued);
	*bypass = true;
	spin_unlock_irqrestore(&request_lock, flags);
	wake_up(&request_wait);
}

static int slabd_thread(void *data)
{
	set_freezable();
	for (;;) {
		struct mem_cgroup *memcg;
		struct reclaim_state reclaim_state = {};
		unsigned long flags, freed;
		unsigned int memalloc_flags;
		gfp_t mask;
		int nid, priority;
		bool stopping;

		wait_event_freezable(request_wait, kthread_should_stop() ||
				     READ_ONCE(state) == SLABD_PENDING);
		spin_lock_irqsave(&request_lock, flags);
		stopping = kthread_should_stop();
		if (state != SLABD_PENDING) {
			spin_unlock_irqrestore(&request_lock, flags);
			if (stopping)
				return 0;
			continue;
		}
		memcg = request.memcg;
		mask = request.mask;
		nid = request.nid;
		priority = request.priority;
		state = SLABD_RUNNING;
		spin_unlock_irqrestore(&request_lock, flags);

		if (!stopping) {
			/* Reclaim callbacks may allocate; don't recurse into reclaim. */
			memalloc_flags = memalloc_noreclaim_save();
			current->reclaim_state = &reclaim_state;
			freed = shrink_slab(mask, nid, memcg, priority);
			current->reclaim_state = NULL;
			memalloc_noreclaim_restore(memalloc_flags);
			atomic64_add(freed, &reclaimed);
		}
		if (memcg)
			mem_cgroup_put(memcg);
		spin_lock_irqsave(&request_lock, flags);
		request.memcg = NULL;
		atomic64_inc(&completed);
		state = SLABD_IDLE;
		spin_unlock_irqrestore(&request_lock, flags);
		if (stopping)
			return 0;
	}
}

static void apply_setting(const char *content)
{
	char *value = cloudengine_getStringByContent(content, CLOUD_KEY);
	bool setting;

	if (!IS_ERR_OR_NULL(value)) {
		if (!kstrtobool(value, &setting))
			WRITE_ONCE(enabled, setting);
		kfree(value);
	}
}

static int config_changed(struct notifier_block *nb, unsigned long event,
			  void *data)
{
	const struct tranlog_config *row = data;

	if (!row || !row->id || strcmp(row->id, CLOUD_ID))
		return NOTIFY_DONE;
	apply_setting(row->content);
	cloudengine_feed_back(CLOUD_ID, 1);
	return NOTIFY_OK;
}

static struct notifier_block config_notifier = { .notifier_call = config_changed };

static int __init slabd_init(void)
{
	char *content;
	int ret;

	worker = kthread_run(slabd_thread, NULL, "kshrink_slabd");
	if (IS_ERR(worker))
		return PTR_ERR(worker);
	ret = register_cloudengine_notifier(&config_notifier);
	if (ret)
		goto stop;
	content = cloudengine_getConfig(CLOUD_ID);
	if (!IS_ERR_OR_NULL(content)) {
		apply_setting(content);
		kfree(content);
	}
	WRITE_ONCE(accepting, true);
	ret = register_trace_android_vh_shrink_slab_bypass(defer_slab, NULL);
	if (!ret)
		return 0;
	WRITE_ONCE(accepting, false);
	unregister_cloudengine_notifier(&config_notifier);
stop:
	kthread_stop(worker);
	return ret;
}

static void __exit slabd_exit(void)
{
	unsigned long flags;

	spin_lock_irqsave(&request_lock, flags);
	accepting = false;
	spin_unlock_irqrestore(&request_lock, flags);
	unregister_cloudengine_notifier(&config_notifier);
	unregister_trace_android_vh_shrink_slab_bypass(defer_slab, NULL);
	tracepoint_synchronize_unregister();
	/* An accepted request is either finished or released by the joined worker. */
	kthread_stop(worker);
}

module_init(slabd_init);
module_exit(slabd_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Transsion X6833B asynchronous background slab reclaim for 6.12");
