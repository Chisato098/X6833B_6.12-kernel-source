// SPDX-License-Identifier: GPL-2.0-only
/* Actual exported AutoK API, RAM provider only; refuses every unmarked guest. */
#include <linux/bitops.h>
#include <linux/mmc/host.h>
#include <linux/mmc/mmc.h>
#include <linux/mmc/sd.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "mtk-mmc-autok.h"

struct ram_host {
	u32 parameters[TRAN_AUTOK_PARAMETERS];
	unsigned int level, begins, ends, writes, write_fail;
	int sample_error, restore_error;
	bool bad_eye;
};
static struct ram_host ram;
static struct mmc_host *mmc;
static struct device *parent;
static unsigned int cases;
module_param(cases, uint, 0444);
static int check(bool condition, const char *text)
{
	cases++;
	if (condition) return 0;
	pr_err("REMAINING17-AUTOK FAIL %s case=%u\n", text, cases); return -EINVAL;
}
#define CHECK(condition, text) do { ret = check(condition, text); if (ret) goto out; } while (0)
static int ram_begin(void *data) { ((struct ram_host *)data)->begins++; return 0; }
static void ram_end(void *data) { ((struct ram_host *)data)->ends++; }
static int ram_snapshot(void *data, u32 *saved)
{
	struct ram_host *r = data;
	memset(saved, 0, sizeof(u32) * TRAN_AUTOK_REGISTERS);
	memcpy(saved, r->parameters, sizeof(r->parameters)); return 0;
}
static int ram_restore(void *data, const u32 *saved)
{
	struct ram_host *r = data;
	if (r->restore_error) return r->restore_error;
	memcpy(r->parameters, saved, sizeof(r->parameters)); return 0;
}
static int ram_initialize(void *data, unsigned int timing, unsigned int flags)
{
	struct ram_host *r = data;
	if (timing != mmc->ios.timing) return -EINVAL;
	if (flags & TRAN_AUTOK_DEFAULTS) memset(r->parameters, 0, sizeof(r->parameters));
	return 0;
}
static int ram_get(void *data, enum tran_autok_parameter p, u32 *value)
{
	struct ram_host *r = data;
	if (p >= TRAN_AUTOK_PARAMETERS) return -EINVAL;
	*value = r->parameters[p]; return 0;
}
static int ram_set(void *data, enum tran_autok_parameter p, u32 value)
{
	struct ram_host *r = data;
	if (p >= TRAN_AUTOK_PARAMETERS) return -EINVAL;
	r->parameters[p] = value;
	r->writes++;
	/* The write was delivered, but the transport reported failure. */
	return r->write_fail && r->writes == r->write_fail ? -EIO : 0;
}
static int ram_test(void *data, enum tran_autok_test test, u32 opcode, struct mmc_card *card)
{
	struct ram_host *r = data;
	u32 delay, first, last;
	if (r->sample_error) return r->sample_error;
	if (r->bad_eye) return -EILSEQ;
	if (test == TRAN_AUTOK_COMMAND) {
		delay = r->parameters[TRAN_AUTOK_CMD_DELAY];
		first = r->parameters[TRAN_AUTOK_CMD_EDGE] ? 10 + r->level : 3;
		last = r->parameters[TRAN_AUTOK_CMD_EDGE] ? 19 + r->level : 7;
	} else if (test == TRAN_AUTOK_DATA) {
		delay = r->parameters[TRAN_AUTOK_DATA_DELAY];
		first = r->parameters[TRAN_AUTOK_DATA_EDGE] ? 3 : 40 + r->level;
		last = r->parameters[TRAN_AUTOK_DATA_EDGE] ? 8 : 51 + r->level;
	} else if (test == TRAN_AUTOK_DS) {
		delay = r->parameters[TRAN_AUTOK_DS_DELAY]; first = 5; last = 14;
	} else return -EINVAL;
	return delay >= first && delay <= last ? 0 : -EILSEQ;
}
static int ram_vcore_get(void *data, unsigned int *level) { *level = ((struct ram_host *)data)->level; return 0; }
static int ram_vcore_set(void *data, unsigned int level)
{
	if (level >= TRAN_AUTOK_LEVELS) return -ERANGE;
	((struct ram_host *)data)->level = level; return 0;
}
static const struct tran_autok_ops ram_ops = {
	.begin = ram_begin, .end = ram_end, .snapshot = ram_snapshot, .restore = ram_restore,
	.initialize = ram_initialize, .get = ram_get, .set = ram_set, .test = ram_test,
	.get_vcore = ram_vcore_get, .set_vcore = ram_vcore_set,
};

static int __init autok_test_init(void)
{
	struct device_node *marker;
	struct tran_autok_result result, before;
	u32 saved[TRAN_AUTOK_PARAMETERS];
	unsigned int i;
	int ret;
	bool registered = false;
	const char *model;
	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt")) return -EPERM;
	marker = of_find_node_by_path("/remaining17-fixture");
	if (!marker) return -EPERM;
	of_node_put(marker);
	parent = root_device_register("remaining17-mmc-ram");
	if (IS_ERR(parent)) return PTR_ERR(parent);
	mmc = mmc_alloc_host(0, parent);
	if (!mmc) { root_device_unregister(parent); return -ENOMEM; }
	mmc->ios.timing = MMC_TIMING_MMC_HS200;
	ret = tran_autok_register(mmc, &ram_ops, THIS_MODULE, &ram, 3);
	CHECK(!ret, "actual provider register"); registered = true;
	CHECK(tran_autok_register(mmc, &ram_ops, THIS_MODULE, &ram, 3) == -EBUSY, "duplicate provider refused");
	CHECK(!autok_init_hs200(mmc), "HS200 init");
	CHECK(!autok_path_sel(mmc), "path configuration");
	CHECK(!msdc_init_tune_path(mmc, MMC_TIMING_MMC_HS200), "typed path selection");
	CHECK(!msdc_init_tune_setting(mmc), "default configuration");
	CHECK(!autok_msdc_tx_setting(mmc), "TX configuration dispatch");
	CHECK(!hs200_execute_tuning(mmc, &result), "HS200 actual exported scan");
	CHECK(result.command_valid && result.data_valid && !result.ds_valid, "HS200 result flags");
	CHECK(result.command_edge == 1 && result.command_delay == 14 && result.data_edge == 0 && result.data_delay == 45, "widest windows selected");
	CHECK(!hs200_execute_tuning_cmd(mmc, &result) && result.command_valid && !result.data_valid, "HS200 command-only scan");
	CHECK(!emmc_execute_autok(mmc, &result), "eMMC dispatch");
	CHECK(!autok_execute_tuning(mmc, MMC_SEND_TUNING_BLOCK_HS200, &result), "opcode dispatch");
	CHECK(!autok_low_speed_switch_edge(mmc, TRAN_AUTOK_CMD_EDGE), "command-edge transition");
	CHECK(ram.parameters[TRAN_AUTOK_CMD_EDGE] == 0, "edge really changed");
	CHECK(autok_low_speed_switch_edge(mmc, TRAN_AUTOK_CMD_DELAY) == -EINVAL, "invalid edge selector");
	CHECK(!hs200_execute_tuning(mmc, &result), "restore valid selected taps");
	CHECK(autok_vcore_merge_sel(mmc, &result) == -ENODATA, "merge needs all vcore levels");
	memcpy(saved, ram.parameters, sizeof(saved));
	for (i = 0; i < TRAN_AUTOK_LEVELS; i++) {
		CHECK(!emmc_execute_dvfs_autok(mmc, i, &result), "per-vcore collection");
		CHECK(ram.level == 0 && !memcmp(saved, ram.parameters, sizeof(saved)), "voltage and original taps restored after collecting other vcore");
	}
	CHECK(!autok_vcore_merge_sel(mmc, &result), "vcore intersection applied");
	CHECK(result.command_delay == 16 && result.data_delay == 47, "merged eye centres");
	ram.sample_error = -ENODEV;
	CHECK(emmc_execute_dvfs_autok(mmc, 2, &result) == -ENODEV, "failed vcore recollection propagates");
	ram.sample_error = 0;
	CHECK(autok_vcore_merge_sel(mmc, &result) == -ENODATA, "failed recollection cannot reuse stale eye");
	mmc->ios.timing = MMC_TIMING_MMC_HS400;
	CHECK(!autok_init_hs400(mmc), "HS400 init");
	CHECK(!hs400_execute_tuning(mmc, NULL, &result) && result.ds_valid && result.ds_delay == 9, "HS400 DS scan");
	CHECK(!hs400_execute_tuning_cmd(mmc, NULL, &result), "HS400 command scan");
	mmc->ios.timing = MMC_TIMING_UHS_SDR104;
	CHECK(!autok_init_sdr104(mmc), "SDR104 init");
	CHECK(!sd_execute_autok(mmc, &result), "SDR104 scan");
	CHECK(!sd_execute_dvfs_autok(mmc, 0, &result), "SDR104 vcore scan");
	CHECK(sd_execute_dvfs_autok(mmc, 4, &result) == -EINVAL, "vcore bound");
	memset(&result, 0xa5, sizeof(result)); before = result;
	CHECK(autok_execute_tuning(mmc, 0, &result) == -EINVAL && !memcmp(&result, &before, sizeof(result)), "invalid opcode leaves output unchanged");
	memcpy(saved, ram.parameters, sizeof(saved));
	ram.bad_eye = true;
	CHECK(sd_execute_autok(mmc, &result) == -EIO, "empty eye rejected");
	CHECK(!memcmp(saved, ram.parameters, sizeof(saved)) && !memcmp(&result, &before, sizeof(result)), "failed scan restored registers and output");
	ram.bad_eye = false;
	for (i = 1; i <= 96; i++) {
		ram.write_fail = i; ram.writes = 0;
		CHECK(sd_execute_autok(mmc, &result) == -EIO, "injected delivered write failure propagates");
		CHECK(!memcmp(saved, ram.parameters, sizeof(saved)), "delivered write rolled back");
		CHECK(!memcmp(&result, &before, sizeof(result)), "no partial scan result on error");
	}
	ram.write_fail = 0; ram.sample_error = -ETIMEDOUT;
	CHECK(sd_execute_autok(mmc, &result) == -ETIMEDOUT, "provider timeout not invented pass");
	ram.sample_error = -ENODEV; ram.restore_error = -EIO;
	CHECK(sd_execute_autok(mmc, &result) == -ENODEV, "first error retained when restore fails");
	ram.sample_error = ram.restore_error = 0;
	CHECK(sd_execute_autok(mmc, &result) == -EIO, "failed rollback quarantines provider");
	tran_autok_unregister(mmc); registered = false;
	CHECK(sd_execute_autok(mmc, &result) == -ENODEV, "withdrawn provider refused");
	CHECK(ram.begins == ram.ends, "balanced provider ownership");
	pr_info("REMAINING17-AUTOK cases=%u result=0\n", cases);
	ret = 0;
out:
	if (registered) tran_autok_unregister(mmc);
	mmc_free_host(mmc); mmc = NULL;
	root_device_unregister(parent);
	return ret;
}
static void __exit autok_test_exit(void) { }
module_init(autok_test_init);
module_exit(autok_test_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Guarded actual AutoK export tests with RAM-only provider; not storage hardware proof");
