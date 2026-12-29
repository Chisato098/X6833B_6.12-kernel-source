/* SPDX-License-Identifier: GPL-2.0-only */
/* Included only by the explicit X6833B experimental MMC provider build, after
 * the genuine 6.12 delay/tuning helpers. No alternate msdc_host layout.
 */
#include "mtk-mmc-autok.h"

static struct mmc_host *msdc_autok_mmc(struct msdc_host *host)
{
	return dev_get_drvdata(host->dev);
}
struct msdc_autok_provider {
	struct msdc_host *host;
	bool saved_doing_retune;
};

static bool msdc_uses_external_autok(struct msdc_host *host)
{
	return of_property_read_bool(host->dev->of_node, "transsion,experimental-autok");
}
static int msdc_autok_begin(void *data)
{
	struct msdc_autok_provider *provider = data;
	struct msdc_host *host = provider->host;
	u32 busy;
	int ret = pm_runtime_resume_and_get(host->dev);
	if (ret < 0) return ret;
	if (host->mrq || msdc_autok_mmc(host)->cqe_on) { ret = -EBUSY; goto put; }
	ret = readl_poll_timeout(host->base + SDC_STS, busy, !(busy & SDC_STS_SDCBUSY), 10, 100000);
	if (!ret) {
		/* These diagnostic entry points can be called outside core retune.
		 * Requests made while scanning must not recurse into this same scan.
		 * MMC host claim serializes this state; preserve a core-owned retune.
		 */
		provider->saved_doing_retune = msdc_autok_mmc(host)->doing_retune;
		msdc_autok_mmc(host)->doing_retune = true;
		return 0;
	}
put:
	pm_runtime_put(host->dev); return ret;
}
static void msdc_autok_end(void *data)
{
	struct msdc_autok_provider *provider = data;
	struct msdc_host *host = provider->host;
	msdc_autok_mmc(host)->doing_retune = provider->saved_doing_retune;
	pm_runtime_mark_last_busy(host->dev); pm_runtime_put_autosuspend(host->dev);
}
static void __iomem *msdc_autok_register_address(struct msdc_host *host, unsigned int index)
{
	static const unsigned int base_regs[] = { MSDC_IOCON, MSDC_PAD_TUNE, MSDC_PAD_TUNE0, MSDC_PAD_TUNE1,
		MSDC_PATCH_BIT, MSDC_PATCH_BIT1, MSDC_PATCH_BIT2, PAD_CMD_TUNE, PAD_DS_TUNE,
		EMMC50_CFG0, SDC_ADV_CFG0, MSDC_NEW_RX_CFG };
	static const unsigned int top_regs[] = { EMMC_TOP_CONTROL, EMMC_TOP_CMD,
		EMMC50_PAD_DS_TUNE, MSDC_TOP_NEW_RX_CFG, LOOP_TEST_CONTROL };
	BUILD_BUG_ON(ARRAY_SIZE(base_regs) + ARRAY_SIZE(top_regs) > TRAN_AUTOK_REGISTERS);
	if (index < ARRAY_SIZE(base_regs)) return host->base + base_regs[index];
	index -= ARRAY_SIZE(base_regs);
	return host->top_base && index < ARRAY_SIZE(top_regs) ? host->top_base + top_regs[index] : NULL;
}
static int msdc_autok_snapshot(void *data, u32 saved[TRAN_AUTOK_REGISTERS])
{
	struct msdc_host *host = ((struct msdc_autok_provider *)data)->host;
	unsigned int i;
	for (i = 0; i < TRAN_AUTOK_REGISTERS; i++) {
		void __iomem *reg = msdc_autok_register_address(host, i);
		saved[i] = reg ? readl(reg) : 0;
	}
	return 0;
}
static int msdc_autok_restore(void *data, const u32 saved[TRAN_AUTOK_REGISTERS])
{
	struct msdc_host *host = ((struct msdc_autok_provider *)data)->host;
	unsigned int i;
	int ret = 0;
	for (i = 0; i < TRAN_AUTOK_REGISTERS; i++) {
		void __iomem *reg = msdc_autok_register_address(host, i);
		if (!reg) continue;
		writel(saved[i], reg);
		if (readl(reg) != saved[i]) ret = -EIO;
	}
	return ret;
}
static int msdc_autok_initialize(void *data, unsigned int timing, unsigned int flags)
{
	struct msdc_host *host = ((struct msdc_autok_provider *)data)->host;
	if (timing != msdc_autok_mmc(host)->ios.timing || flags & ~(TRAN_AUTOK_DEFAULTS | TRAN_AUTOK_PATH | TRAN_AUTOK_TX))
		return -EINVAL;
	if (flags & TRAN_AUTOK_DEFAULTS) {
		writel(host->def_tune_para.iocon, host->base + MSDC_IOCON);
		writel(host->def_tune_para.pad_tune, host->base + host->dev_comp->pad_tune_reg);
		if (host->top_base) {
			writel(host->def_tune_para.emmc_top_control, host->top_base + EMMC_TOP_CONTROL);
			writel(host->def_tune_para.emmc_top_cmd, host->top_base + EMMC_TOP_CMD);
		}
	}
	if (flags & TRAN_AUTOK_PATH) {
		if (!host->dev_comp->data_tune) return -EOPNOTSUPP;
		if (host->top_base) {
			sdr_set_bits(host->top_base + EMMC_TOP_CONTROL, PAD_DAT_RD_RXDLY_SEL);
			sdr_set_bits(host->top_base + EMMC_TOP_CMD, PAD_CMD_RD_RXDLY_SEL);
		} else sdr_set_bits(host->base + host->dev_comp->pad_tune_reg,
				  MSDC_PAD_TUNE_RD_SEL | MSDC_PAD_TUNE_CMD_SEL);
	}
	if (flags & TRAN_AUTOK_TX) {
		if (!support_new_tx(host->dev_comp->new_tx_ver)) return -EOPNOTSUPP;
		msdc_new_tx_rx_setting(host, timing);
	}
	return 0;
}
static int msdc_autok_get(void *data, enum tran_autok_parameter parameter, u32 *value)
{
	struct msdc_host *host = ((struct msdc_autok_provider *)data)->host;
	u32 first, second, enabled;
	if (!value) return -EINVAL;
	switch (parameter) {
	case TRAN_AUTOK_CMD_EDGE:
		sdr_get_field(host->base + MSDC_IOCON, MSDC_IOCON_RSPL, value); return 0;
	case TRAN_AUTOK_DATA_EDGE:
		sdr_get_field(host->base + MSDC_IOCON, MSDC_IOCON_DSPL, value); return 0;
	case TRAN_AUTOK_CMD_DELAY:
		if (host->top_base) {
			sdr_get_field(host->top_base + EMMC_TOP_CMD, PAD_CMD_RXDLY, &first);
			sdr_get_field(host->top_base + EMMC_TOP_CMD, PAD_CMD_RXDLY2, &second);
			sdr_get_field(host->top_base + EMMC_TOP_CMD, PAD_CMD_RD_RXDLY2_SEL, &enabled);
		} else {
			sdr_get_field(host->base + MSDC_PAD_TUNE0, MSDC_PAD_TUNE_CMDRDLY, &first);
			sdr_get_field(host->base + MSDC_PAD_TUNE1, MSDC_PAD_TUNE_CMDRDLY, &second);
			sdr_get_field(host->base + MSDC_PAD_TUNE1, MSDC_PAD_TUNE_CMD_SEL, &enabled);
		}
		*value = enabled ? second + 32 : first; return 0;
	case TRAN_AUTOK_DATA_DELAY:
		if (host->top_base) {
			sdr_get_field(host->top_base + EMMC_TOP_CONTROL, PAD_DAT_RD_RXDLY, &first);
			sdr_get_field(host->top_base + EMMC_TOP_CONTROL, PAD_DAT_RD_RXDLY2, &second);
			sdr_get_field(host->top_base + EMMC_TOP_CONTROL, PAD_DAT_RD_RXDLY2_SEL, &enabled);
		} else {
			sdr_get_field(host->base + MSDC_PAD_TUNE0, MSDC_PAD_TUNE_DATRRDLY, &first);
			sdr_get_field(host->base + MSDC_PAD_TUNE1, MSDC_PAD_TUNE_DATRRDLY, &second);
			sdr_get_field(host->base + MSDC_PAD_TUNE1, MSDC_PAD_TUNE_RD_SEL, &enabled);
		}
		*value = enabled ? second + 32 : first; return 0;
	case TRAN_AUTOK_DS_DELAY:
		if (host->top_base) sdr_get_field(host->top_base + EMMC50_PAD_DS_TUNE, PAD_DS_DLY1, value);
		else sdr_get_field(host->base + PAD_DS_TUNE, PAD_DS_TUNE_DLY1, value);
		return 0;
	default: return -EINVAL;
	}
}
static int msdc_autok_set(void *data, enum tran_autok_parameter parameter, u32 value)
{
	struct msdc_host *host = ((struct msdc_autok_provider *)data)->host;
	switch (parameter) {
	case TRAN_AUTOK_CMD_EDGE:
		if (value > 1) return -ERANGE;
		sdr_set_field(host->base + MSDC_IOCON, MSDC_IOCON_RSPL, value); return 0;
	case TRAN_AUTOK_DATA_EDGE:
		if (value > 1) return -ERANGE;
		sdr_set_field(host->base + MSDC_IOCON, MSDC_IOCON_DSPL, value); return 0;
	case TRAN_AUTOK_CMD_DELAY:
		if (value > 63) return -ERANGE;
		msdc_set_cmd_delay(host, value); return 0;
	case TRAN_AUTOK_DATA_DELAY:
		if (value > 63) return -ERANGE;
		msdc_set_data_delay(host, value); return 0;
	case TRAN_AUTOK_DS_DELAY:
		if (value > 31 || msdc_autok_mmc(host)->ios.timing != MMC_TIMING_MMC_HS400) return -ERANGE;
		if (host->top_base) {
			sdr_set_bits(host->top_base + EMMC50_PAD_DS_TUNE, PAD_DS_DLY_SEL);
			sdr_set_field(host->top_base + EMMC50_PAD_DS_TUNE, PAD_DS_DLY1, value);
		} else {
			sdr_set_bits(host->base + PAD_DS_TUNE, PAD_DS_TUNE_DLY_SEL);
			sdr_set_field(host->base + PAD_DS_TUNE, PAD_DS_TUNE_DLY1, value);
		}
		return 0;
	default: return -EINVAL;
	}
}
static int msdc_autok_test(void *data, enum tran_autok_test test, u32 opcode, struct mmc_card *card)
{
	struct msdc_host *host = ((struct msdc_autok_provider *)data)->host;
	struct mmc_host *mmc = msdc_autok_mmc(host);
	u32 card_status;
	u8 *ext_csd = NULL;
	bool was_hs400_tuning;
	int ret, command_error = INT_MAX;
	if (card && (card->host != mmc || mmc_card_removed(card))) return -ENODEV;
	if (mmc->ops->get_cd) {
		ret = mmc->ops->get_cd(mmc);
		if (ret <= 0) return ret ?: -ENODEV;
	}
	if (test == TRAN_AUTOK_COMMAND && mmc->ios.timing != MMC_TIMING_MMC_HS400) {
		/* Initial tuning precedes mmc->card publication. CMD19/21 already
		 * carries its command CRC result independently of the untrained data.
		 * A sentinel retains allocation/argument errors before request issue.
		 */
		ret = mmc_send_tuning(mmc, opcode, &command_error);
		if (command_error != INT_MAX) ret = command_error;
	} else if (test == TRAN_AUTOK_COMMAND) {
		if (!card) return -ENODEV;
		ret = mmc_send_status(card, &card_status);
	}
	else if (test == TRAN_AUTOK_DS) {
		if (!card) return -ENODEV;
		was_hs400_tuning = host->hs400_tuning;
		host->hs400_tuning = true;
		ret = mmc_get_ext_csd(card, &ext_csd);
		host->hs400_tuning = was_hs400_tuning;
		kfree(ext_csd);
	} else if (test == TRAN_AUTOK_DATA) ret = mmc_send_tuning(mmc, opcode, NULL);
	else return -EINVAL;
	if (card && mmc_card_removed(card)) return -ENODEV;
	/* A bounded command/data timeout at the scanned tap is an invalid eye
	 * sample. Removal and other transport errors are not folded into success.
	 */
	return ret == -ETIMEDOUT || ret == -EIO ? -EILSEQ : ret;
}
static const struct tran_autok_ops msdc_autok_ops = {
	.begin = msdc_autok_begin, .end = msdc_autok_end,
	.snapshot = msdc_autok_snapshot, .restore = msdc_autok_restore,
	.initialize = msdc_autok_initialize, .get = msdc_autok_get, .set = msdc_autok_set,
	.test = msdc_autok_test,
	/* No uncoordinated global-vcore regulator writes. DVFS hooks require the
	 * real platform DVFS owner; absence is explicitly EOPNOTSUPP.
	 */
};
static int msdc_register_external_autok(struct msdc_host *host)
{
	struct msdc_autok_provider *provider;
	u32 trials;
	int ret;
	if (!msdc_uses_external_autok(host)) return 0;
	provider = devm_kzalloc(host->dev, sizeof(*provider), GFP_KERNEL);
	if (!provider) return -ENOMEM;
	provider->host = host;
	ret = of_property_read_u32(host->dev->of_node, "transsion,autok-trials", &trials);
	return ret ?: tran_autok_register(msdc_autok_mmc(host), &msdc_autok_ops, THIS_MODULE, provider, trials);
}
