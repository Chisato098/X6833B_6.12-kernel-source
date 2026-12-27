// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2019 MediaTek Inc.
 * MT6789 SPM TWAM. Adapted from MediaTek's GPL pmsr/twam implementation
 * in hoshiyomiX/android_kernel_infinix_gt30pro, blob d6188d4ea964df74fb98e845ea1472021639843d.
 */

#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>

#include "spmtwam.h"
#define CREATE_TRACE_POINTS
#include "spmtwam_events.h"

#define TWAM_ENABLE	BIT(0)
#define TWAM_SPEED	BIT(1)
#define TWAM_IRQ	BIT(2)

enum twam_reg {
	CONTROL, WINDOW, SELECT, MASK, STATUS, LAST0, LAST1, LAST2, LAST3, REG_COUNT,
};

static const char * const reg_names[REG_COUNT] = {
	"spm_twam_con", "spm_twam_window_len", "spm_twam_idle_sel",
	"spm_irq_mask", "spm_irq_sta", "spm_twam_last_sta0", "spm_twam_last_sta1",
	"spm_twam_last_sta2", "spm_twam_last_sta3",
};

struct twam {
	void __iomem *reg[REG_COUNT];
	int irq;
	spmtwam_handler_t handler;
	bool valid[4];
	struct proc_dir_entry *root;
};

/* The exported API selects one SPM. Serialize probe/remove independently
 * of IRQ dispatch so proc_remove() can wait for pending file operations.
 */
static DEFINE_MUTEX(twam_devices);
static DEFINE_SPINLOCK(twam_lock);
static struct twam *active;
static struct spmtwam_cfg profile;

static void stop_locked(struct twam *t)
{
	if (!t->handler)
		return;
	t->handler = NULL;
	writel(readl(t->reg[CONTROL]) & ~TWAM_ENABLE, t->reg[CONTROL]);
	writel(readl(t->reg[MASK]) | TWAM_IRQ, t->reg[MASK]);
	writel(TWAM_IRQ, t->reg[STATUS]);
}

static int start_locked(struct twam *t, struct spmtwam_cfg *cfg, spmtwam_handler_t handler)
{
	u32 sel = 0, ctrl = TWAM_ENABLE;
	unsigned int i;

	if (!cfg || !handler)
		return -EINVAL;
	if (t->handler)
		return -EAGAIN;
	if (!cfg->spmtwam_window_len)
		cfg->spmtwam_window_len = cfg->spmtwam_speed_mode ?
			WINDOW_LEN_SPEED : WINDOW_LEN_NORMAL;
	if (cfg->spmtwam_speed_mode)
		ctrl |= TWAM_SPEED;
	for (i = 0; i < ARRAY_SIZE(cfg->ch); i++) {
		struct spmtwam_channel *ch = &cfg->ch[i];

		t->valid[i] = ch->id < 32;
		sel |= (((ch->signal & 3) << 5) | (ch->id & 31)) << (8 * i);
		ctrl |= (ch->montype & 3) << (4 + 2 * i);
	}
	t->handler = handler;
	writel(sel, t->reg[SELECT]);
	writel(cfg->spmtwam_window_len, t->reg[WINDOW]);
	writel(ctrl, t->reg[CONTROL]);
	writel(readl(t->reg[MASK]) & ~TWAM_IRQ, t->reg[MASK]);
	return 0;
}

int spmtwam_monitor(bool enable, struct spmtwam_cfg *cfg, spmtwam_handler_t handler)
{
	unsigned long flags;
	int ret = 0, irq = 0;

	spin_lock_irqsave(&twam_lock, flags);
	if (!active) {
		ret = -ENODEV;
	} else if (enable) {
		ret = start_locked(active, cfg, handler);
	} else {
		irq = active->irq;
		stop_locked(active);
	}
	spin_unlock_irqrestore(&twam_lock, flags);
	/* A client stopping from its IRQ callback must not wait for itself. */
	if (irq && !in_interrupt() && !irqs_disabled())
		synchronize_irq(irq);
	return ret;
}
EXPORT_SYMBOL(spmtwam_monitor);

static irqreturn_t twam_irq(int irq, void *data)
{
	struct spmtwam_result result = {};
	struct twam *t = data;
	spmtwam_handler_t handler;
	unsigned long flags;
	unsigned int i;
	u32 sel, ctrl;

	spin_lock_irqsave(&twam_lock, flags);
	if (!(readl(t->reg[STATUS]) & TWAM_IRQ)) {
		spin_unlock_irqrestore(&twam_lock, flags);
		return IRQ_NONE;
	}
	handler = t->handler;
	if (handler) {
		sel = readl(t->reg[SELECT]);
		ctrl = readl(t->reg[CONTROL]);
		result.cfg.spmtwam_speed_mode = !!(ctrl & TWAM_SPEED);
		result.cfg.spmtwam_window_len = readl(t->reg[WINDOW]);
		for (i = 0; i < ARRAY_SIZE(result.value); i++) {
			struct spmtwam_channel *ch = &result.cfg.ch[i];

			ch->signal = (sel >> (8 * i + 5)) & 3;
			ch->montype = (ctrl >> (2 * i + 4)) & 3;
			ch->id = t->valid[i] ? (sel >> (8 * i)) & 31 : U32_MAX;
			if (t->valid[i])
				result.value[i] = readl(t->reg[LAST0 + i]);
		}
		udelay(40); /* At least one 32 kHz period before acknowledgment. */
	}
	/* This register is shared with SPM: acknowledge only the TWAM bit. */
	writel(TWAM_IRQ, t->reg[STATUS]);
	spin_unlock_irqrestore(&twam_lock, flags);
	if (handler)
		handler(&result);
	return IRQ_HANDLED;
}

static void reset_profile(void)
{
	unsigned int i;

	profile.spmtwam_speed_mode = DEFAULT_SPEED_MODE;
	profile.spmtwam_window_len = 0;
	for (i = 0; i < ARRAY_SIZE(profile.ch); i++) {
		profile.ch[i].signal = 0;
		profile.ch[i].id = U32_MAX;
		profile.ch[i].montype = DEFAULT_MONTYPE;
	}
}

static void trace_result(struct spmtwam_result *r)
{
	unsigned int i;

	trace_spmtwam(r->value[0], r->value[1], r->value[2], r->value[3]);
	for (i = 0; i < ARRAY_SIZE(r->value); i++) {
		const struct spmtwam_channel *ch = &r->cfg.ch[i];
		bool fast = r->cfg.spmtwam_speed_mode;
		u32 ratio = fast ? GET_EVENT_RATIO_SPEED(r->value[i]) :
			GET_EVENT_RATIO_NORMAL(r->value[i]);

		if (ch->id < 32)
			pr_info_ratelimited("spmtwam (sel%d:%d) ratio: %u/1000 %s, %u\n",
					    ch->signal, ch->id, ratio, fast ? "high" : "normal",
					    r->value[i]);
	}
}

static int profile_show(struct seq_file *m, void *unused)
{
	static const char * const modes[] = { "rising", "falling", "high level", "low level" };
	struct spmtwam_cfg cfg;
	u32 *value = m->private;
	unsigned long flags;
	unsigned int i;
	bool running;

	spin_lock_irqsave(&twam_lock, flags);
	if (value) {
		u32 v = *value;

		spin_unlock_irqrestore(&twam_lock, flags);
		seq_printf(m, "%d\n", (s32)v);
		return 0;
	}
	cfg = profile;
	running = active && active->handler == trace_result;
	spin_unlock_irqrestore(&twam_lock, flags);
	seq_printf(m, "spmtwam state:\nenable %d\n", running);
	seq_printf(m, "speed_mode %d (0: low, 1: high)\n", cfg.spmtwam_speed_mode);
	seq_printf(m, "window_len %u (0x%x)\n", cfg.spmtwam_window_len, cfg.spmtwam_window_len);
	for (i = 0; i < ARRAY_SIZE(cfg.ch); i++) {
		struct spmtwam_channel *ch = &cfg.ch[i];

		if (ch->id >= 32)
			seq_printf(m, "ch%d: off\n", i);
		else
			seq_printf(m, "ch%d: signal %u id %u montype %u (%s)\n", i,
				   ch->signal, ch->id, ch->montype, modes[ch->montype]);
	}
	return 0;
}

static int profile_open(struct inode *inode, struct file *file)
{
	return single_open(file, profile_show, pde_data(inode));
}

static bool valid_setting(u32 *field, u32 value)
{
	unsigned int i;

	if (!field || field == &profile.spmtwam_speed_mode)
		return value <= 1;
	if (field == &profile.spmtwam_window_len)
		return true;
	for (i = 0; i < ARRAY_SIZE(profile.ch); i++)
		if (field == &profile.ch[i].id)
			return value <= 31 || value == U32_MAX;
	return value <= 3;
}

static ssize_t profile_write(struct file *file, const char __user *buf, size_t count, loff_t *pos)
{
	u32 *field = pde_data(file_inode(file));
	unsigned long flags;
	u32 value;
	int ret;

	ret = kstrtou32_from_user(buf, count, 10, &value);
	if (ret)
		return ret;
	if (!valid_setting(field, value))
		return -EINVAL;
	spin_lock_irqsave(&twam_lock, flags);
	if (!active) {
		ret = -ENODEV;
	} else if (field) {
		if (active->handler == trace_result)
			ret = -EBUSY;
		else
			*field = value;
	} else if (value) {
		ret = start_locked(active, &profile, trace_result);
	} else if (active->handler && active->handler != trace_result) {
		ret = -EBUSY;
	} else {
		stop_locked(active);
		reset_profile();
	}
	spin_unlock_irqrestore(&twam_lock, flags);
	if (ret)
		return ret;
	return count;
}

static const struct proc_ops profile_ops = {
	.proc_open = profile_open,
	.proc_read = seq_read,
	.proc_write = profile_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static bool add_setting(struct proc_dir_entry *dir, const char *name, u32 *value)
{
	return proc_create_data(name, 0644, dir, &profile_ops, value);
}

static int create_profile(struct twam *t)
{
	struct proc_dir_entry *dir;
	unsigned int i;
	char name[8];

	t->root = proc_mkdir("spmtwam", NULL);
	if (!t->root || !add_setting(t->root, "state", NULL) ||
	    !add_setting(t->root, "speed_mode", &profile.spmtwam_speed_mode) ||
	    !add_setting(t->root, "window_len", &profile.spmtwam_window_len))
		return -ENOMEM;
	for (i = 0; i < ARRAY_SIZE(profile.ch); i++) {
		snprintf(name, sizeof(name), "ch%u", i);
		dir = proc_mkdir(name, t->root);
		if (!dir || !add_setting(dir, "signal", &profile.ch[i].signal) ||
		    !add_setting(dir, "id", &profile.ch[i].id) ||
		    !add_setting(dir, "montype", &profile.ch[i].montype))
			return -ENOMEM;
	}
	return 0;
}

static int spmtwam_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource *res;
	void __iomem *base;
	struct twam *t;
	unsigned long flags;
	unsigned int i, j;
	u32 offset;
	int ret;

	guard(mutex)(&twam_devices);
	if (active)
		return -EBUSY;
	t = devm_kzalloc(dev, sizeof(*t), GFP_KERNEL);
	if (!t)
		return -ENOMEM;
	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res || resource_size(res) < sizeof(u32))
		return -EINVAL;
	/* SPM sleep and TWAM share a register window on MT6789. */
	base = devm_ioremap(dev, res->start, resource_size(res));
	if (!base)
		return -ENOMEM;
	for (i = 0; i < REG_COUNT; i++) {
		if (of_property_read_u32(dev->of_node, reg_names[i], &offset) ||
		    !IS_ALIGNED(offset, sizeof(u32)) || offset > resource_size(res) - sizeof(u32))
			return dev_err_probe(dev, -EINVAL, "invalid %s\n", reg_names[i]);
		t->reg[i] = base + offset;
		for (j = 0; j < i; j++)
			if (t->reg[j] == t->reg[i])
				return -EINVAL;
	}
	t->irq = platform_get_irq(pdev, 0);
	if (t->irq < 0)
		return t->irq;
	ret = devm_request_irq(dev, t->irq, twam_irq, IRQF_NO_SUSPEND, "TWAM", t);
	if (ret)
		return dev_err_probe(dev, ret, "cannot request TWAM IRQ\n");
	reset_profile();
	ret = create_profile(t);
	if (ret) {
		proc_remove(t->root);
		return ret;
	}
	platform_set_drvdata(pdev, t);
	spin_lock_irqsave(&twam_lock, flags);
	active = t;
	spin_unlock_irqrestore(&twam_lock, flags);
	return 0;
}

static void spmtwam_remove(struct platform_device *pdev)
{
	struct twam *t = platform_get_drvdata(pdev);
	unsigned long flags;

	guard(mutex)(&twam_devices);
	proc_remove(t->root);
	spin_lock_irqsave(&twam_lock, flags);
	stop_locked(t);
	active = NULL;
	spin_unlock_irqrestore(&twam_lock, flags);
	devm_free_irq(&pdev->dev, t->irq, t);
}

static const struct of_device_id spmtwam_of_ids[] = {
	{ .compatible = "mediatek,spmtwam" },
	{}
};
MODULE_DEVICE_TABLE(of, spmtwam_of_ids);

static struct platform_driver spmtwam_drv = {
	.probe = spmtwam_probe,
	.remove = spmtwam_remove,
	.driver = {
		.name = "spmtwam",
		.of_match_table = spmtwam_of_ids,
	},
};
module_platform_driver(spmtwam_drv);

MODULE_DESCRIPTION("MediaTek MT6789 SPM activity monitor");
MODULE_AUTHOR("JM Lai <jm.lai@mediatek.com>");
MODULE_LICENSE("GPL");
