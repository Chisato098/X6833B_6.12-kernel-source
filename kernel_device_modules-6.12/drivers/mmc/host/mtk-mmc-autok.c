// SPDX-License-Identifier: GPL-2.0-only
/* X6833B AutoK 6.12 port: bounded physical tap scans, atomic result/rollback,
 * SDR104/HS200/HS400 and per-vcore merge, with a typed owned MMC provider.
 * Contract: supplied V908 module; comparison reference: MiCode xaga-s-oss,
 * 56ec519f688b624acf71a2dc3b81dd29dd23664b, mtk-mmc-autok.[ch] (GPL-2.0).
 * This implementation does not copy that tree's msdc_host/private offsets.
 */
#include <linux/atomic.h>
#include <linux/device.h>
#include <linux/kref.h>
#include <linux/list.h>
#include <linux/mmc/host.h>
#include <linux/mmc/mmc.h>
#include <linux/mmc/sd.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include "../core/core.h"
#include "mtk-mmc-autok.h"

struct tran_autok_host {
	struct list_head node;
	struct kref ref;
	struct mutex lock;
	struct mmc_host *mmc;
	const struct tran_autok_ops *ops;
	struct module *owner;
	void *data;
	atomic_t stopped;
	unsigned int trials;
	struct tran_autok_result levels[TRAN_AUTOK_LEVELS];
	unsigned int valid_levels;
	bool failed;
};
static LIST_HEAD(autok_hosts);
static DEFINE_MUTEX(hosts_lock);

static int status(int ret) { return ret > 0 ? -EIO : ret; }
static void free_host(struct kref *ref)
{
	struct tran_autok_host *host = container_of(ref, struct tran_autok_host, ref);
	put_device(mmc_dev(host->mmc)); kfree(host);
}
static struct tran_autok_host *find_host(struct mmc_host *mmc)
{
	struct tran_autok_host *host, *found = NULL;
	mutex_lock(&hosts_lock);
	list_for_each_entry(host, &autok_hosts, node) {
		if (host->mmc == mmc) { kref_get(&host->ref); found = host; break; }
	}
	mutex_unlock(&hosts_lock); return found;
}
int tran_autok_register(struct mmc_host *mmc, const struct tran_autok_ops *ops,
			struct module *owner, void *data, unsigned int trials)
{
	struct tran_autok_host *host, *entry;
	int ret = 0;
	if (!mmc || !ops || !ops->begin || !ops->end || !ops->snapshot || !ops->restore ||
	    !ops->initialize || !ops->get || !ops->set || !ops->test || !trials || trials > 40)
		return -EINVAL;
	host = kzalloc(sizeof(*host), GFP_KERNEL); if (!host) return -ENOMEM;
	host->mmc = mmc; host->ops = ops; host->owner = owner; host->data = data; host->trials = trials;
	kref_init(&host->ref); mutex_init(&host->lock); get_device(mmc_dev(mmc));
	mutex_lock(&hosts_lock);
	list_for_each_entry(entry, &autok_hosts, node) if (entry->mmc == mmc) { ret = -EBUSY; break; }
	if (!ret) list_add_tail(&host->node, &autok_hosts);
	mutex_unlock(&hosts_lock);
	if (ret) kref_put(&host->ref, free_host);
	return ret;
}
EXPORT_SYMBOL_GPL(tran_autok_register);
void tran_autok_unregister(struct mmc_host *mmc)
{
	struct tran_autok_host *host, *found = NULL;
	mutex_lock(&hosts_lock);
	list_for_each_entry(host, &autok_hosts, node) if (host->mmc == mmc) {
		found = host; atomic_set(&host->stopped, 1); list_del(&host->node); break;
	}
	mutex_unlock(&hosts_lock);
	if (!found) return;
	mutex_lock(&found->lock); found->ops = NULL; mutex_unlock(&found->lock);
	kref_put(&found->ref, free_host);
}
EXPORT_SYMBOL_GPL(tran_autok_unregister);

/* Claim before the per-host mutex, like the actual MMC tuning caller. Reentrant
 * MMC claims by the current task are supported; removal never holds a claim
 * while waiting for a callback that needs this mutex.
 */
static int begin_host(struct tran_autok_host *host)
{
	int ret;
	mmc_claim_host(host->mmc);
	mutex_lock(&host->lock);
	if (host->failed) { ret = -EIO; goto unlock; }
	if (atomic_read(&host->stopped) || !host->ops || !try_module_get(host->owner)) {
		ret = -ENODEV; goto unlock;
	}
	ret = status(host->ops->begin(host->data));
	if (ret) { module_put(host->owner); goto unlock; }
	return 0;
unlock:
	mutex_unlock(&host->lock); mmc_release_host(host->mmc); return ret;
}
static void end_host(struct tran_autok_host *host)
{
	host->ops->end(host->data); module_put(host->owner);
	mutex_unlock(&host->lock); mmc_release_host(host->mmc);
}
static bool tuning_timing(unsigned int timing)
{
	return timing == MMC_TIMING_UHS_SDR104 || timing == MMC_TIMING_MMC_HS200 || timing == MMC_TIMING_MMC_HS400;
}
static int set_checked(struct tran_autok_host *host, enum tran_autok_parameter parameter, u32 value)
{
	u32 actual;
	int ret = status(host->ops->set(host->data, parameter, value));
	if (!ret) ret = status(host->ops->get(host->data, parameter, &actual));
	if (!ret && actual != value) ret = -EIO;
	return ret;
}

/* Select the centre of the widest contiguous good interval. The pad delay
 * chain is linear, not circular: tap63 and tap0 must not become one fake eye.
 * Ties retain the earlier interval. A one-tap interval is valid but observable;
 * physical eye margin remains a separate validation requirement.
 */
static int select_delay(u64 good, unsigned int taps, u8 *delay, unsigned int *width)
{
	unsigned int i, start = 0, run = 0, best = 0, best_start = 0;
	if (!taps || taps > 64 || !delay) return -EINVAL;
	for (i = 0; i < taps; i++) {
		if (good & BIT_ULL(i)) {
			if (!run) start = i;
			run++;
			if (run > best) { best = run; best_start = start; }
		} else run = 0;
	}
	if (!best) return -EIO;
	*delay = best_start + (best - 1) / 2;
	if (width) *width = best;
	return 0;
}
static int scan(struct tran_autok_host *host, enum tran_autok_test test, u32 opcode, u64 pass[2],
		u8 *chosen_edge, u8 *chosen_delay, struct mmc_card *card)
{
	enum tran_autok_parameter edge = test == TRAN_AUTOK_COMMAND ? TRAN_AUTOK_CMD_EDGE : TRAN_AUTOK_DATA_EDGE;
	enum tran_autok_parameter delay = test == TRAN_AUTOK_COMMAND ? TRAN_AUTOK_CMD_DELAY :
		(test == TRAN_AUTOK_DS ? TRAN_AUTOK_DS_DELAY : TRAN_AUTOK_DATA_DELAY);
	unsigned int e, tap, trial, edges = test == TRAN_AUTOK_DS ? 1 : 2;
	unsigned int taps = test == TRAN_AUTOK_DS ? 32 : 64, widths[2] = { };
	u8 selected[2] = { };
	int ret;
	for (e = 0; e < edges; e++) {
		pass[e] = 0;
		if (test != TRAN_AUTOK_DS) { ret = set_checked(host, edge, e); if (ret) return ret; }
		for (tap = 0; tap < taps; tap++) {
			if (atomic_read(&host->stopped)) return -ENODEV;
			ret = set_checked(host, delay, tap); if (ret) return ret;
			for (trial = 0; trial < host->trials; trial++) {
				ret = status(host->ops->test(host->data, test, opcode, card));
				if (ret == -EILSEQ) break;
				if (ret) return ret;
			}
			if (trial == host->trials) pass[e] |= BIT_ULL(tap);
			cond_resched();
		}
		select_delay(pass[e], taps, &selected[e], &widths[e]);
	}
	e = edges == 2 && widths[1] > widths[0] ? 1 : 0;
	if (!widths[e]) return -EIO;
	if (test != TRAN_AUTOK_DS) { ret = set_checked(host, edge, e); if (ret) return ret; }
	ret = set_checked(host, delay, selected[e]);
	if (!ret) { *chosen_edge = e; *chosen_delay = selected[e]; }
	return ret;
}
static int apply_result(struct tran_autok_host *host, const struct tran_autok_result *result)
{
	int ret = 0;
	if (result->command_valid) {
		ret = set_checked(host, TRAN_AUTOK_CMD_EDGE, result->command_edge);
		if (!ret) ret = set_checked(host, TRAN_AUTOK_CMD_DELAY, result->command_delay);
	}
	if (!ret && result->data_valid) {
		ret = set_checked(host, TRAN_AUTOK_DATA_EDGE, result->data_edge);
		if (!ret) ret = set_checked(host, TRAN_AUTOK_DATA_DELAY, result->data_delay);
	}
	if (!ret && result->ds_valid) ret = set_checked(host, TRAN_AUTOK_DS_DELAY, result->ds_delay);
	return ret;
}
static int run_locked(struct tran_autok_host *host, u32 opcode, bool command_only,
		      struct tran_autok_result *out, struct mmc_card *card)
{
	struct tran_autok_result result = { .timing = host->mmc->ios.timing };
	u32 saved[TRAN_AUTOK_REGISTERS];
	u64 ds[2] = { };
	u8 ignored;
	int ret, cleanup;
	if (!out || !tuning_timing(result.timing)) return -EINVAL;
	if (opcode != (result.timing == MMC_TIMING_UHS_SDR104 ? MMC_SEND_TUNING_BLOCK : MMC_SEND_TUNING_BLOCK_HS200))
		return -EINVAL;
	ret = status(host->ops->snapshot(host->data, saved)); if (ret) return ret;
	ret = status(host->ops->initialize(host->data, result.timing, TRAN_AUTOK_PATH));
	if (!ret) ret = scan(host, TRAN_AUTOK_COMMAND, opcode, result.command_pass, &result.command_edge, &result.command_delay, card);
	if (!ret) result.command_valid = true;
	if (!ret && !command_only && result.timing != MMC_TIMING_MMC_HS400) {
		ret = scan(host, TRAN_AUTOK_DATA, opcode, result.data_pass, &result.data_edge, &result.data_delay, card);
		if (!ret) result.data_valid = true;
	}
	if (!ret && !command_only && result.timing == MMC_TIMING_MMC_HS400) {
		ret = scan(host, TRAN_AUTOK_DS, opcode, ds, &ignored, &result.ds_delay, card);
		if (!ret) { result.ds_pass = ds[0]; result.ds_valid = true; }
	}
	if (!ret) ret = apply_result(host, &result);
	if (!ret) {
		/* Re-test the final selected combination, not just independent maps. */
		ret = status(host->ops->test(host->data, TRAN_AUTOK_COMMAND, opcode, card));
		if (!ret && !command_only) ret = status(host->ops->test(host->data,
			result.ds_valid ? TRAN_AUTOK_DS : TRAN_AUTOK_DATA, opcode, card));
	}
	if (ret) {
		cleanup = status(host->ops->restore(host->data, saved));
		if (cleanup) {
			host->failed = true; host->valid_levels = 0;
			dev_err(mmc_dev(host->mmc), "AutoK rollback failed: %d (original %d)\n", cleanup, ret);
		}
		return ret;
	}
	*out = result; return 0;
}
static int execute(struct mmc_host *mmc, unsigned int timing, bool command_only,
		   struct tran_autok_result *out, struct mmc_card *card)
{
	struct tran_autok_host *host;
	int ret;
	if (!mmc || !out || mmc->ios.timing != timing) return -EINVAL;
	host = find_host(mmc); if (!host) return -ENODEV;
	ret = begin_host(host);
	if (!ret) {
		ret = mmc->ios.timing != timing ? -EINVAL : run_locked(host,
			timing == MMC_TIMING_UHS_SDR104 ? MMC_SEND_TUNING_BLOCK : MMC_SEND_TUNING_BLOCK_HS200,
			command_only, out, card ?: mmc->card);
		end_host(host);
	}
	kref_put(&host->ref, free_host); return ret;
}
int autok_execute_tuning(struct mmc_host *mmc, u32 opcode, struct tran_autok_result *out)
{
	if (!mmc || opcode != (mmc->ios.timing == MMC_TIMING_UHS_SDR104 ? MMC_SEND_TUNING_BLOCK : MMC_SEND_TUNING_BLOCK_HS200)) return -EINVAL;
	return execute(mmc, mmc->ios.timing, false, out, NULL);
}
EXPORT_SYMBOL(autok_execute_tuning);
int hs200_execute_tuning(struct mmc_host *mmc, struct tran_autok_result *out)
{ return execute(mmc, MMC_TIMING_MMC_HS200, false, out, NULL); }
int hs200_execute_tuning_cmd(struct mmc_host *mmc, struct tran_autok_result *out)
{ return execute(mmc, MMC_TIMING_MMC_HS200, true, out, NULL); }
int hs400_execute_tuning(struct mmc_host *mmc, struct mmc_card *card, struct tran_autok_result *out)
{ return execute(mmc, MMC_TIMING_MMC_HS400, false, out, card); }
int hs400_execute_tuning_cmd(struct mmc_host *mmc, struct mmc_card *card, struct tran_autok_result *out)
{ return execute(mmc, MMC_TIMING_MMC_HS400, true, out, card); }
int sd_execute_autok(struct mmc_host *mmc, struct tran_autok_result *out)
{ return execute(mmc, MMC_TIMING_UHS_SDR104, false, out, NULL); }
int emmc_execute_autok(struct mmc_host *mmc, struct tran_autok_result *out)
{
	if (!mmc || (mmc->ios.timing != MMC_TIMING_MMC_HS200 && mmc->ios.timing != MMC_TIMING_MMC_HS400)) return -EINVAL;
	return execute(mmc, mmc->ios.timing, false, out, NULL);
}
EXPORT_SYMBOL(hs200_execute_tuning);
EXPORT_SYMBOL(hs200_execute_tuning_cmd);
EXPORT_SYMBOL(hs400_execute_tuning);
EXPORT_SYMBOL(hs400_execute_tuning_cmd);
EXPORT_SYMBOL(sd_execute_autok);
EXPORT_SYMBOL(emmc_execute_autok);

static int initialize(struct mmc_host *mmc, unsigned int timing, unsigned int flags)
{
	struct tran_autok_host *host;
	u32 saved[TRAN_AUTOK_REGISTERS];
	int ret, cleanup;
	if (!mmc || !tuning_timing(timing)) return -EINVAL;
	host = find_host(mmc); if (!host) return -ENODEV;
	ret = begin_host(host);
	if (!ret) {
		ret = status(host->ops->snapshot(host->data, saved));
		if (!ret) {
			ret = status(host->ops->initialize(host->data, timing, flags));
			if (ret) {
				cleanup = status(host->ops->restore(host->data, saved));
				if (cleanup) { host->failed = true; host->valid_levels = 0; dev_err(mmc_dev(mmc), "AutoK init rollback failed: %d\n", cleanup); }
			}
			else if (flags & TRAN_AUTOK_DEFAULTS) host->valid_levels = 0;
		}
		end_host(host);
	}
	kref_put(&host->ref, free_host); return ret;
}
int autok_path_sel(struct mmc_host *mmc) { return mmc ? initialize(mmc, mmc->ios.timing, TRAN_AUTOK_PATH) : -EINVAL; }
int autok_init_sdr104(struct mmc_host *mmc) { return initialize(mmc, MMC_TIMING_UHS_SDR104, TRAN_AUTOK_DEFAULTS | TRAN_AUTOK_PATH); }
int autok_init_hs200(struct mmc_host *mmc) { return initialize(mmc, MMC_TIMING_MMC_HS200, TRAN_AUTOK_DEFAULTS | TRAN_AUTOK_PATH); }
int autok_init_hs400(struct mmc_host *mmc) { return initialize(mmc, MMC_TIMING_MMC_HS400, TRAN_AUTOK_DEFAULTS | TRAN_AUTOK_PATH); }
int msdc_init_tune_path(struct mmc_host *mmc, unsigned int timing) { return initialize(mmc, timing, TRAN_AUTOK_PATH); }
int msdc_init_tune_setting(struct mmc_host *mmc) { return mmc ? initialize(mmc, mmc->ios.timing, TRAN_AUTOK_DEFAULTS) : -EINVAL; }
int autok_msdc_tx_setting(struct mmc_host *mmc) { return mmc ? initialize(mmc, mmc->ios.timing, TRAN_AUTOK_TX) : -EINVAL; }
EXPORT_SYMBOL(autok_path_sel);
EXPORT_SYMBOL(autok_init_sdr104);
EXPORT_SYMBOL(autok_init_hs200);
EXPORT_SYMBOL(autok_init_hs400);
EXPORT_SYMBOL(msdc_init_tune_path);
EXPORT_SYMBOL(msdc_init_tune_setting);
EXPORT_SYMBOL(autok_msdc_tx_setting);

int autok_low_speed_switch_edge(struct mmc_host *mmc, enum tran_autok_parameter edge)
{
	struct tran_autok_host *host;
	u32 value;
	u32 saved[TRAN_AUTOK_REGISTERS];
	int ret, cleanup;
	if (!mmc || (edge != TRAN_AUTOK_CMD_EDGE && edge != TRAN_AUTOK_DATA_EDGE)) return -EINVAL;
	host = find_host(mmc); if (!host) return -ENODEV;
	ret = begin_host(host);
	if (!ret) {
		ret = status(host->ops->snapshot(host->data, saved));
		if (!ret) {
			ret = status(host->ops->get(host->data, edge, &value));
			if (!ret && value > 1) ret = -ERANGE;
			if (!ret) ret = set_checked(host, edge, value ^ 1);
			if (ret) { cleanup = status(host->ops->restore(host->data, saved)); if (cleanup) { host->failed = true; host->valid_levels = 0; } }
		}
		end_host(host);
	}
	kref_put(&host->ref, free_host); return ret;
}
EXPORT_SYMBOL(autok_low_speed_switch_edge);

static int dvfs_tuning(struct mmc_host *mmc, unsigned int level, bool emmc, struct tran_autok_result *out)
{
	struct tran_autok_host *host;
	struct tran_autok_result result;
	u32 saved[TRAN_AUTOK_REGISTERS];
	unsigned int previous;
	int ret, restore;
	if (!mmc || !out || level >= TRAN_AUTOK_LEVELS ||
	    (!emmc && mmc->ios.timing != MMC_TIMING_UHS_SDR104) ||
	    (emmc && mmc->ios.timing != MMC_TIMING_MMC_HS200 && mmc->ios.timing != MMC_TIMING_MMC_HS400)) return -EINVAL;
	host = find_host(mmc); if (!host) return -ENODEV;
	ret = begin_host(host);
	if (ret) goto put;
	host->valid_levels &= ~BIT(level);
	if (!host->ops->get_vcore || !host->ops->set_vcore) { ret = -EOPNOTSUPP; goto end; }
	ret = status(host->ops->get_vcore(host->data, &previous));
	if (ret) goto end;
	if (previous >= TRAN_AUTOK_LEVELS) { ret = -ERANGE; goto end; }
	ret = status(host->ops->snapshot(host->data, saved));
	if (ret) goto end;
	ret = status(host->ops->set_vcore(host->data, level));
	if (!ret) ret = run_locked(host, emmc ? MMC_SEND_TUNING_BLOCK_HS200 : MMC_SEND_TUNING_BLOCK, false, &result, mmc->card);
	/* Even a failed regulator/DVFS write may have taken effect. */
	restore = status(host->ops->set_vcore(host->data, previous));
	if (restore) { host->failed = true; host->valid_levels = 0; }
	if (!ret) ret = restore;
	/* A result collected at a different vcore is metadata until merge. Do not
	 * leave those taps installed after restoring the previous voltage level.
	 */
	restore = status(host->ops->restore(host->data, saved));
	if (restore) { host->failed = true; host->valid_levels = 0; }
	if (!ret) ret = restore;
	if (!ret) { host->levels[level] = result; host->valid_levels |= BIT(level); *out = result; }
end:
	end_host(host);
put:
	kref_put(&host->ref, free_host); return ret;
}
int sd_execute_dvfs_autok(struct mmc_host *mmc, unsigned int level, struct tran_autok_result *out)
{ return dvfs_tuning(mmc, level, false, out); }
int emmc_execute_dvfs_autok(struct mmc_host *mmc, unsigned int level, struct tran_autok_result *out)
{ return dvfs_tuning(mmc, level, true, out); }
EXPORT_SYMBOL(sd_execute_dvfs_autok);
EXPORT_SYMBOL(emmc_execute_dvfs_autok);

int autok_vcore_merge_sel(struct mmc_host *mmc, struct tran_autok_result *out)
{
	struct tran_autok_host *host;
	struct tran_autok_result result = { };
	u32 saved[TRAN_AUTOK_REGISTERS];
	unsigned int i, edge, width[2];
	u8 selected[2];
	bool first = true;
	int ret = 0;
	int cleanup;
	if (!mmc || !out) return -EINVAL;
	host = find_host(mmc); if (!host) return -ENODEV;
	ret = begin_host(host); if (ret) goto put;
	if (host->valid_levels != GENMASK(TRAN_AUTOK_LEVELS - 1, 0)) { ret = -ENODATA; goto end; }
	for (i = 0; i < TRAN_AUTOK_LEVELS; i++) if (host->valid_levels & BIT(i)) {
		const struct tran_autok_result *r = &host->levels[i];
		if (first) { result = *r; first = false; continue; }
		if (r->timing != result.timing || r->command_valid != result.command_valid ||
		    r->data_valid != result.data_valid || r->ds_valid != result.ds_valid) { ret = -EINVAL; goto end; }
		for (edge = 0; edge < 2; edge++) { result.command_pass[edge] &= r->command_pass[edge]; result.data_pass[edge] &= r->data_pass[edge]; }
		result.ds_pass &= r->ds_pass;
	}
	if (first || result.timing != mmc->ios.timing) { ret = -ENODATA; goto end; }
#define MERGE(kind) do { \
	width[0] = width[1] = 0; selected[0] = selected[1] = 0; \
	select_delay(result.kind##_pass[0], 64, &selected[0], &width[0]); \
	select_delay(result.kind##_pass[1], 64, &selected[1], &width[1]); \
	edge = width[1] > width[0] ? 1 : 0; \
	if (!width[edge]) { ret = -EIO; goto end; } \
	result.kind##_edge = edge; result.kind##_delay = selected[edge]; \
} while (0)
	if (result.command_valid) MERGE(command);
	if (result.data_valid) MERGE(data);
#undef MERGE
	if (result.ds_valid) { ret = select_delay(result.ds_pass, 32, &result.ds_delay, NULL); if (ret) goto end; }
	ret = status(host->ops->snapshot(host->data, saved));
	if (ret) goto end;
	ret = apply_result(host, &result);
	if (!ret) ret = status(host->ops->test(host->data, TRAN_AUTOK_COMMAND,
		mmc->ios.timing == MMC_TIMING_UHS_SDR104 ? MMC_SEND_TUNING_BLOCK : MMC_SEND_TUNING_BLOCK_HS200, mmc->card));
	if (!ret) ret = status(host->ops->test(host->data, result.ds_valid ? TRAN_AUTOK_DS : TRAN_AUTOK_DATA,
		mmc->ios.timing == MMC_TIMING_UHS_SDR104 ? MMC_SEND_TUNING_BLOCK : MMC_SEND_TUNING_BLOCK_HS200, mmc->card));
	if (ret) {
		cleanup = status(host->ops->restore(host->data, saved));
		if (cleanup) { host->failed = true; host->valid_levels = 0; }
	} else *out = result;
end:
	end_host(host);
put:
	kref_put(&host->ref, free_host); return ret;
}
EXPORT_SYMBOL(autok_vcore_merge_sel);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Experimental X6833B typed MMC AutoK scans and vcore merge for 6.12");
