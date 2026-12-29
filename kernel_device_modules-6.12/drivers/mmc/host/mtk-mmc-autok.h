/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_MTK_MMC_AUTOK_H
#define _X6833B_MTK_MMC_AUTOK_H
#include <linux/types.h>
struct mmc_host;
struct mmc_card;
struct module;

/* Typed 6.12 interface: never cast a 5.10 msdc_host or its result byte array.
 * All register access is through the actual MMC provider, under MMC host claim
 * and its runtime/clock/CQE ownership. Voltage-level changes need its real
 * DVFS owner; absent capability is an explicit error, not invented tuning.
 */
enum tran_autok_parameter { TRAN_AUTOK_CMD_EDGE, TRAN_AUTOK_CMD_DELAY,
	TRAN_AUTOK_DATA_EDGE, TRAN_AUTOK_DATA_DELAY, TRAN_AUTOK_DS_DELAY,
	TRAN_AUTOK_PARAMETERS };
enum tran_autok_test { TRAN_AUTOK_COMMAND, TRAN_AUTOK_DATA, TRAN_AUTOK_DS };
enum tran_autok_init { TRAN_AUTOK_PATH = 1, TRAN_AUTOK_DEFAULTS = 2, TRAN_AUTOK_TX = 4 };
#define TRAN_AUTOK_LEVELS 4
#define TRAN_AUTOK_REGISTERS 24
struct tran_autok_result {
	u32 timing;
	u64 command_pass[2], data_pass[2], ds_pass;
	u8 command_edge, command_delay, data_edge, data_delay, ds_delay;
	bool command_valid, data_valid, ds_valid;
};
struct tran_autok_ops {
	int (*begin)(void *data);
	void (*end)(void *data);
	int (*snapshot)(void *data, u32 saved[TRAN_AUTOK_REGISTERS]);
	int (*restore)(void *data, const u32 saved[TRAN_AUTOK_REGISTERS]);
	int (*initialize)(void *data, unsigned int timing, unsigned int flags);
	int (*get)(void *data, enum tran_autok_parameter parameter, u32 *value);
	int (*set)(void *data, enum tran_autok_parameter parameter, u32 value);
	/* A sample mismatch is -EILSEQ; transport/timeout/removal errors retain
	 * their distinct errno and abort, rather than becoming a passing tap.
	 */
	int (*test)(void *data, enum tran_autok_test test, u32 opcode, struct mmc_card *card);
	int (*get_vcore)(void *data, unsigned int *level);
	int (*set_vcore)(void *data, unsigned int level);
};
int tran_autok_register(struct mmc_host *mmc, const struct tran_autok_ops *ops,
			struct module *owner, void *data, unsigned int trials);
void tran_autok_unregister(struct mmc_host *mmc);
int autok_path_sel(struct mmc_host *mmc);
int autok_init_sdr104(struct mmc_host *mmc);
int autok_init_hs200(struct mmc_host *mmc);
int autok_init_hs400(struct mmc_host *mmc);
int msdc_init_tune_path(struct mmc_host *mmc, unsigned int timing);
int msdc_init_tune_setting(struct mmc_host *mmc);
int autok_msdc_tx_setting(struct mmc_host *mmc);
int autok_low_speed_switch_edge(struct mmc_host *mmc, enum tran_autok_parameter edge);
int autok_execute_tuning(struct mmc_host *mmc, u32 opcode, struct tran_autok_result *out);
int hs200_execute_tuning(struct mmc_host *mmc, struct tran_autok_result *out);
int hs200_execute_tuning_cmd(struct mmc_host *mmc, struct tran_autok_result *out);
/* Initial HS400 tuning runs before mmc->card publication. The core caller must
 * retain the supplied card for the complete synchronous operation.
 */
int hs400_execute_tuning(struct mmc_host *mmc, struct mmc_card *card, struct tran_autok_result *out);
int hs400_execute_tuning_cmd(struct mmc_host *mmc, struct mmc_card *card, struct tran_autok_result *out);
int sd_execute_autok(struct mmc_host *mmc, struct tran_autok_result *out);
int emmc_execute_autok(struct mmc_host *mmc, struct tran_autok_result *out);
int sd_execute_dvfs_autok(struct mmc_host *mmc, unsigned int level, struct tran_autok_result *out);
int emmc_execute_dvfs_autok(struct mmc_host *mmc, unsigned int level, struct tran_autok_result *out);
int autok_vcore_merge_sel(struct mmc_host *mmc, struct tran_autok_result *out);
#endif
