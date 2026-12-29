// SPDX-License-Identifier: GPL-2.0-only
/* Actual PMIF request functions, with an explicitly RAM-only MMIO simulator. */
#include <linux/clk.h>
#include <linux/interrupt.h>
#include <linux/iopoll.h>
#include <linux/irqdomain.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spmi.h>

static u32 fixture_readl(const void __iomem *addr);
static void fixture_writel(u32 value, void __iomem *addr);

/* No driver registration, exported replacements or physical register access. */
#undef module_platform_driver
#define module_platform_driver(driver)
#undef EXPORT_SYMBOL
#define EXPORT_SYMBOL(symbol)
#undef readl
#undef writel
#define readl fixture_readl
#define writel fixture_writel
#include "spmi-mtk-pmif-core.c"
#undef readl
#undef writel
#undef module_platform_driver

static struct pmif *active;
static unsigned int cases, failures, reads, writes, fault;
static u32 sent, written;
module_param(cases, uint, 0444);
module_param(failures, uint, 0444);

#define CHECK(expr) do { \
	cases++; \
	if (!(expr)) { \
		failures++; \
		pr_err("SPMI-PMIF FAIL line=%d expr=%s\n", __LINE__, #expr); \
	} \
} while (0)

static bool in_bank(const void __iomem *addr, const void __iomem *base)
{
	return base && (unsigned long)addr >= (unsigned long)base &&
	       (unsigned long)addr <= (unsigned long)base + 4092;
}

static u32 fixture_readl(const void __iomem *addr)
{
	reads++;
	if (!active || (!in_bank(addr, active->pmif_base[0]) &&
			!in_bank(addr, active->spmimst_base[0]))) {
		CHECK(false);
		return 0;
	}
	return *(u32 __force *)addr;
}

static void fixture_writel(u32 value, void __iomem *addr)
{
	u32 *status;

	writes++;
	if (!active || (!in_bank(addr, active->pmif_base[0]) &&
			!in_bank(addr, active->spmimst_base[0]))) {
		CHECK(false);
		return;
	}
	*(u32 __force *)addr = value;
	status = (u32 __force *)(active->pmif_base[0] + active->regs[active->chan.ch_sta]);
	if (addr == active->pmif_base[0] + active->regs[active->chan.ch_send]) {
		sent = value;
		if (value & BIT(29)) {
			written = *(u32 __force *)(active->pmif_base[0] + active->regs[active->chan.wdata]);
			*status = fault == 1 ? BIT(18) : 0;
		} else if (fault != 2) {
			*(u32 __force *)(active->pmif_base[0] + active->regs[active->chan.rdata]) = 0x44332211;
			*status = SWINF_WFVLDCLR << 1;
			if (fault == 1)
				*status |= BIT(18);
		}
	} else if (addr == active->pmif_base[0] + active->regs[active->chan.ch_rdy]) {
		*status = 0;
	} else if (addr == active->spmimst_base[0] + active->spmimst_regs[SPMI_OP_ST_CTRL]) {
		*(u32 __force *)(active->spmimst_base[0] + active->spmimst_regs[SPMI_OP_ST_STA]) =
			fault == 2 ? 0 : SPMI_OP_ST_BUSY;
	}
}

static void reset_ram(void)
{
	memset((void __force *)active->pmif_base[0], 0, 4096);
	memset((void __force *)active->spmimst_base[0], 0, 4096);
	reads = writes = sent = written = fault = 0;
}

static void request_tests(struct spmi_controller *ctrl)
{
	u8 data[8], input[] = { 0xa1, 0xb2, 0xc3, 0xd4 };
	unsigned int sid, opc, len, before;
	int ret, kind;
	size_t invalid_lengths[] = { 0, 5, 256, SIZE_MAX };

	for (sid = SPMI_MAX_SLAVE_ID; sid <= U8_MAX; sid++) {
		before = reads + writes;
		CHECK(ctrl->read_cmd(ctrl, SPMI_CMD_EXT_READL, sid, 0, data, 1) == -EINVAL);
		CHECK(ctrl->write_cmd(ctrl, SPMI_CMD_EXT_WRITEL, sid, 0, input, 1) == -EINVAL);
		CHECK(ctrl->cmd(ctrl, SPMI_CMD_RESET, sid) == -EINVAL);
		CHECK(reads + writes == before);
	}
	for (len = 0; len < ARRAY_SIZE(invalid_lengths); len++) {
		before = reads + writes;
		CHECK(ctrl->read_cmd(ctrl, SPMI_CMD_EXT_READL, 0, 0, data, invalid_lengths[len]) == -EINVAL);
		CHECK(ctrl->write_cmd(ctrl, SPMI_CMD_EXT_WRITEL, 0, 0, input, invalid_lengths[len]) == -EINVAL);
		CHECK(reads + writes == before);
	}
	CHECK(ctrl->read_cmd(ctrl, SPMI_CMD_EXT_READL, 0, 0, NULL, 1) == -EINVAL);
	CHECK(ctrl->write_cmd(ctrl, SPMI_CMD_EXT_WRITEL, 0, 0, NULL, 1) == -EINVAL);
	spmidev[0].path = ARRAY_SIZE(active->pmif_base);
	CHECK(ctrl->read_cmd(ctrl, SPMI_CMD_EXT_READL, 0, 0, data, 1) == -ENODEV);
	spmidev[0].path = 1;
	CHECK(ctrl->read_cmd(ctrl, SPMI_CMD_EXT_READL, 0, 0, data, 1) == -ENODEV);
	CHECK(ctrl->write_cmd(ctrl, SPMI_CMD_EXT_WRITEL, 0, 0, input, 1) == -ENODEV);
	CHECK(ctrl->cmd(ctrl, SPMI_CMD_RESET, 0) == -ENODEV);
	spmidev[0].path = 0;

	for (opc = 0; opc <= U8_MAX; opc++) {
		kind = opc >= 0x60 && opc <= 0x7f ? PMIF_CMD_REG :
			((opc >= 0x20 && opc <= 0x2f) || (opc >= 0x38 && opc <= 0x3f) ?
			 PMIF_CMD_EXT_REG_LONG : -1);
		for (len = 1; len <= 4; len++) {
			reset_ram();
			memset(data, 0xa5, sizeof(data));
			ret = ctrl->read_cmd(ctrl, opc, 0, 0x1234, data + 1, len);
			if (kind < 0) {
				CHECK(ret == -EINVAL && reads == 0 && writes == 0);
			} else {
				CHECK(ret == 0);
				CHECK(sent == ((u32)kind << 30 | (len - 1) << 16 | 0x1234));
				CHECK(!memcmp(data + 1, "\x11\x22\x33\x44", len));
				CHECK(data[0] == 0xa5 && data[len + 1] == 0xa5);
			}
		}
		kind = opc >= 0x40 && opc <= 0x5f ? PMIF_CMD_REG :
			(opc <= 0xf || (opc >= 0x30 && opc <= 0x37) ? PMIF_CMD_EXT_REG_LONG :
			 (opc >= 0x80 ? PMIF_CMD_REG_0 : -1));
		for (len = 1; len <= 4; len++) {
			u32 value = 0;

			reset_ram();
			ret = ctrl->write_cmd(ctrl, opc, 0, 0x1234, input, len);
			if (kind < 0) {
				CHECK(ret == -EINVAL && reads == 0 && writes == 0);
			} else {
				memcpy(&value, input, len);
				CHECK(ret == 0 && written == value);
				CHECK(sent == ((u32)kind << 30 | BIT(29) | (len - 1) << 16 | 0x1234));
			}
		}
	}
	reset_ram();
	fault = 1;
	memset(data, 0xa5, sizeof(data));
	CHECK(ctrl->read_cmd(ctrl, SPMI_CMD_EXT_READL, 0, 0, data, 4) == -EIO);
	CHECK(!memcmp(data, "\xa5\xa5\xa5\xa5", 4));
	reset_ram();
	fault = 1;
	CHECK(ctrl->write_cmd(ctrl, SPMI_CMD_EXT_WRITEL, 0, 0, input, 4) == -EIO);
	for (opc = SPMI_CMD_RESET; opc <= SPMI_CMD_WAKEUP; opc++) {
		reset_ram();
		CHECK(ctrl->cmd(ctrl, opc, 0) == 0);
	}
	reset_ram();
	fault = 2;
	CHECK(ctrl->read_cmd(ctrl, SPMI_CMD_EXT_READL, 0, 0, data, 4) == -ETIMEDOUT);
	CHECK(!raw_spin_is_locked(&active->lock_m));
	reset_ram();
	fault = 2;
	CHECK(ctrl->cmd(ctrl, SPMI_CMD_RESET, 0) == -ETIMEDOUT);
	CHECK(!raw_spin_is_locked(&active->lock_m));
}

static int __init pmif_test_init(void)
{
	struct platform_device *parent;
	struct spmi_controller *one = NULL, *two = NULL;
	struct pmif *other;
	struct device_node *marker;
	const char *model;
	int ret = -ENOMEM;

	marker = of_find_node_by_path("/spmi-pmif-fixture");
	if (!marker)
		return -ENODEV;
	of_node_put(marker);
	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt"))
		return -ENODEV;
	parent = platform_device_alloc("spmi-pmif-ram-test", PLATFORM_DEVID_NONE);
	if (!parent)
		return -ENOMEM;
	one = spmi_controller_alloc(&parent->dev, sizeof(struct pmif));
	two = spmi_controller_alloc(&parent->dev, sizeof(struct pmif));
	if (!one || !two)
		goto out;
	CHECK(pmif_init_controller(one, NULL) == -ENODEV);
	/* Direct callback invocation must supply the driver-core association. */
	parent->dev.driver = &mtk_spmi_driver.driver;
	CHECK(mtk_spmi_driver.probe(parent) == -ENODEV);
	parent->dev.driver = NULL;
	CHECK(pmif_init_controller(one, mt6853_pmif_arb) == 0);
	CHECK(pmif_init_controller(two, mt6853_pmif_arb) == 0);
	active = spmi_controller_get_drvdata(one);
	other = spmi_controller_get_drvdata(two);
	CHECK(active != other && active != mt6853_pmif_arb && other != mt6853_pmif_arb);
	CHECK(active->spmic == one && other->spmic == two);
	active->pmif_base[0] = (void __iomem *)kzalloc(4096, GFP_KERNEL);
	active->spmimst_base[0] = (void __iomem *)kzalloc(4096, GFP_KERNEL);
	if (!active->pmif_base[0] || !active->spmimst_base[0])
		goto out;
	CHECK(!other->pmif_base[0] && !mt6853_pmif_arb[0].pmif_base[0]);
	CHECK(!other->spmimst_base[0] && !mt6853_pmif_arb[0].spmimst_base[0]);
	request_tests(one);
	pr_info("SPMI-PMIF cases=%u failures=%u\n", cases, failures);
	ret = failures ? -EINVAL : 0;
out:
	if (active) {
		kfree((void __force *)active->pmif_base[0]);
		kfree((void __force *)active->spmimst_base[0]);
		active = NULL;
	}
	if (two)
		spmi_controller_put(two);
	if (one)
		spmi_controller_put(one);
	platform_device_put(parent);
	return ret;
}

static void __exit pmif_test_exit(void) { }
module_init(pmif_test_init);
module_exit(pmif_test_exit);
