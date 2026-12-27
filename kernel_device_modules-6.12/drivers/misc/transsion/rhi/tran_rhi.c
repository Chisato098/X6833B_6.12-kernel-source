// SPDX-License-Identifier: GPL-2.0-only
/*
 * X6833B storage health interface. The vendor storage_feature_cloudctl
 * service collects the measurements and writes one padded key=value per
 * syscall. The tranHwInfo HAL consumes a different, ordered CSV projection.
 * This driver keeps the latest samples in memory. It never issues storage
 * commands, updates firmware, or logs IDs or measurements.
 */
#include <linux/ctype.h>
#include <linux/kstrtox.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/uaccess.h>

#include "tran_rhi.h"

#define RHI_RECORD_SIZE	48
#define RHI_COLUMNS	53

enum rhi_index {
	RHI_WRITTEN, RHI_READ, RHI_RUNTIME_BB, RHI_INIT_BB,
	RHI_LVDF_3V3, RHI_LVDF_1V8, RHI_ECC, RHI_UECC, RHI_CORRUPT,
	RHI_LVDF, RHI_FLASH, RHI_POWER_COUNT, RHI_CAP, RHI_CUMULATIVE_INIT,
	RHI_RECLAIM, RHI_RECLAIM_SLC, RHI_RECLAIM_TLC, RHI_SB, RHI_POWER_LOSS,
	RHI_MAX_SLC, RHI_MIN_SLC, RHI_AVG_SLC, RHI_RESERVED_SLC,
	RHI_MAX_MLC, RHI_MIN_MLC, RHI_AVG_MLC, RHI_RESERVED_MLC,
	RHI_MIN_TLC, RHI_MAX_TLC, RHI_AVG_TLC, RHI_FFU_PASS, RHI_FFU_FAIL,
	RHI_WAF, RHI_RESERVED_TLC, RHI_SRAM, RHI_ERASE_FAIL, RHI_PROGRAM_FAIL,
	RHI_READ_FAIL, RHI_INIT, RHI_MAX_TEMP, RHI_MIN_TEMP, RHI_TEMP_CE0,
	RHI_RECOVERED, RHI_RETRY_FAIL_SLC, RHI_RETRY_FAIL_TLC,
	RHI_RETRY_OK_SLC, RHI_RETRY_OK_TLC, RHI_HID, RHI_DIRTY,
	RHI_WITH_REBUILD, RHI_WITHOUT_REBUILD, RHI_RETRIES, RHI_SLC_LIFE,
	RHI_TLC_LIFE, RHI_SLCS, RHI_TLCS, RHI_GC,
	RHI_FLASH_TYPE,
	RHI_LIFE_A,
	RHI_LIFE_B,
	RHI_PRE_EOL,
	RHI_TOTAL_ERASE_TLC,
	RHI_VDT_DROP,
	RHI_COUNT,
};

/* V908 display order and one-based upload columns. Zero omits a field
 * from the HAL report. Spelling and case are part of the proc ABI.
 */
static const struct {
	const char *key;
	u8 column;
} fields[RHI_COUNT] = {
	[RHI_WRITTEN] = { "writen_data", 1 },
	[RHI_READ] = { "read_data", 2 },
	[RHI_RUNTIME_BB] = { "runtime_bb", 4 },
	[RHI_INIT_BB] = { "init_bb", 5 },
	[RHI_LVDF_3V3] = { "lvdf_3v3", 6 },
	[RHI_LVDF_1V8] = { "lvdf_1v8", 7 },
	[RHI_ECC] = { "ecc_error" },
	[RHI_UECC] = { "uecc_error", 11 },
	[RHI_CORRUPT] = { "mdata_corrupt", 12 },
	[RHI_LVDF] = { "lvdf_count", 8 },
	[RHI_FLASH] = { "flash_data", 3 },
	[RHI_POWER_COUNT] = { "power_count", 10 },
	[RHI_CAP] = { "raw_card_cap" },
	[RHI_CUMULATIVE_INIT] = { "cumulative_init" },
	[RHI_RECLAIM] = { "read_reclaim", 13 },
	[RHI_RECLAIM_SLC] = { "rd_reclaim_slc", 14 },
	[RHI_RECLAIM_TLC] = { "rd_reclaim_tlc", 15 },
	[RHI_SB] = { "remain_sb", 25 },
	[RHI_POWER_LOSS] = { "power_loss", 9 },
	[RHI_MAX_SLC] = { "max_erase_slc", 16 },
	[RHI_MIN_SLC] = { "min_erase_slc", 17 },
	[RHI_AVG_SLC] = { "avg_erase_slc", 18 },
	[RHI_RESERVED_SLC] = { "total_reserved_slc", 26 },
	[RHI_MAX_MLC] = { "max_erase_mlc", 19 },
	[RHI_MIN_MLC] = { "min_erase_mlc", 20 },
	[RHI_AVG_MLC] = { "avg_erase_mlc", 21 },
	[RHI_RESERVED_MLC] = { "total_reserved_mlc", 27 },
	[RHI_MIN_TLC] = { "min_erase_tlc", 23 },
	[RHI_MAX_TLC] = { "max_erase_tlc", 22 },
	[RHI_AVG_TLC] = { "avg_erase_tlc", 24 },
	[RHI_FFU_PASS] = { "ffu_pass_cnt", 28 },
	[RHI_FFU_FAIL] = { "ffu_fail_cnt", 29 },
	[RHI_WAF] = { "waf", 30 },
	[RHI_RESERVED_TLC] = { "total_reserved_tlc", 31 },
	[RHI_SRAM] = { "sram_fail_count", 32 },
	[RHI_ERASE_FAIL] = { "runtime_bb_erase_fail_count", 33 },
	[RHI_PROGRAM_FAIL] = { "runtime_bb_program_fail_count", 34 },
	[RHI_READ_FAIL] = { "runtime_bb_read_fail_count", 35 },
	[RHI_INIT] = { "total_initialization_count", 36 },
	[RHI_MAX_TEMP] = { "max_NAND_temperature", 37 },
	[RHI_MIN_TEMP] = { "min_NAND_temperature", 38 },
	[RHI_TEMP_CE0] = { "current_temperature_NAND_CE0", 39 },
	[RHI_RECOVERED] = { "sudden_power_loss_recovery_success_count", 40 },
	[RHI_RETRY_FAIL_SLC] = { "read_retry_fail_count_slc", 41 },
	[RHI_RETRY_FAIL_TLC] = { "read_retry_fail_count_tlc", 42 },
	[RHI_RETRY_OK_SLC] = { "read_retry_success_count_slc", 43 },
	[RHI_RETRY_OK_TLC] = { "read_retry_success_count_tlc", 44 },
	[RHI_HID] = { "HID_enable_count", 45 },
	[RHI_DIRTY] = { "Dirty_state", 46 },
	[RHI_WITH_REBUILD] = { "Sudden_PowerLoss_Rec_with_rebuild", 47 },
	[RHI_WITHOUT_REBUILD] = { "Sudden_PowerLoss_Rec_without_rebuild", 48 },
	[RHI_RETRIES] = { "Read_retry_count", 49 },
	[RHI_SLC_LIFE] = { "SLC_USED_Life", 50 },
	[RHI_TLC_LIFE] = { "TLC_USED_Life", 51 },
	[RHI_SLCS] = { "sb_num_slc", 52 },
	[RHI_TLCS] = { "sb_num_tlc", 53 },
	[RHI_GC] = { "total_data_gc_count" },
	[RHI_FLASH_TYPE] = { "flash_type" },
	[RHI_LIFE_A] = { "lifea" },
	[RHI_LIFE_B] = { "lifeb" },
	[RHI_PRE_EOL] = { "pre_eol" },
	[RHI_TOTAL_ERASE_TLC] = { "total_erase_tlc" },
	[RHI_VDT_DROP] = { "VDT_drop" },
};

struct rhi_sample {
	int value[RHI_COUNT];
	char flash_id[RHI_RECORD_SIZE];
	char revision[32];
};

static DEFINE_SPINLOCK(rhi_lock);
static struct rhi_sample sample;
static struct proc_dir_entry *rhi_dir;

static int lifetime(const struct rhi_sample *s)
{
	return max(s->value[RHI_LIFE_A], s->value[RHI_LIFE_B]);
}

int get_rom_life_time(void)
{
	unsigned long flags;
	int value;

	spin_lock_irqsave(&rhi_lock, flags);
	value = lifetime(&sample);
	spin_unlock_irqrestore(&rhi_lock, flags);
	return value;
}
EXPORT_SYMBOL(get_rom_life_time);

int get_rom_avg_erase_tlc(void)
{
	return READ_ONCE(sample.value[RHI_AVG_TLC]);
}
EXPORT_SYMBOL(get_rom_avg_erase_tlc);

int get_total_gc_count(void)
{
	return READ_ONCE(sample.value[RHI_GC]);
}
EXPORT_SYMBOL(get_total_gc_count);

static void snapshot(struct rhi_sample *out)
{
	unsigned long flags;

	spin_lock_irqsave(&rhi_lock, flags);
	*out = sample;
	spin_unlock_irqrestore(&rhi_lock, flags);
}

static int healthinfo_show(struct seq_file *seq, void *unused)
{
	struct rhi_sample s;
	unsigned int i;

	snapshot(&s);
	seq_printf(seq, "flash_type=%s\n", s.value[RHI_FLASH_TYPE] == 1 ? "EMMC" : "UFS");
	seq_printf(seq, "FlashID=%s\nFwRev=%s\n", s.flash_id, s.revision);
	seq_printf(seq, "lifetime=%d\nlife_a=%d\nlife_b=%d\npre_eol=%d\n",
		   lifetime(&s), s.value[RHI_LIFE_A], s.value[RHI_LIFE_B], s.value[RHI_PRE_EOL]);
	for (i = 0; i < RHI_FLASH_TYPE; i++)
		seq_printf(seq, "%s=%d\n", fields[i].key, s.value[i]);
	return 0;
}

static int healthinfo_upload(struct seq_file *seq, void *unused)
{
	struct rhi_sample s;
	int csv[RHI_COLUMNS] = {};
	unsigned int i;

	snapshot(&s);
	if (!s.value[RHI_POWER_COUNT])
		s.value[RHI_POWER_COUNT] = s.value[RHI_CUMULATIVE_INIT];
	for (i = 0; i < ARRAY_SIZE(fields); i++) {
		if (fields[i].column)
			csv[fields[i].column - 1] = s.value[i];
	}
	for (i = 0; i < ARRAY_SIZE(csv); i++)
		seq_printf(seq, "%s%d", i ? "," : "", csv[i]);
	return 0;
}

static int update_field(const char *key, const char *value)
{
	unsigned long flags;
	unsigned int i;
	int n, ret;

	if (!strcmp(key, "FlashID") || !strcmp(key, "FwRev")) {
		bool id = !strcmp(key, "FlashID");
		size_t size = id ? sizeof(sample.flash_id) : sizeof(sample.revision);

		if (strlen(value) >= size)
			return -E2BIG;
		for (i = 0; value[i]; i++) {
			if (!isprint(value[i]))
				return -EINVAL;
		}
		spin_lock_irqsave(&rhi_lock, flags);
		strscpy_pad(id ? sample.flash_id : sample.revision, value, size);
		spin_unlock_irqrestore(&rhi_lock, flags);
		return 0;
	}
	for (i = 0; i < ARRAY_SIZE(fields); i++) {
		if (strcmp(key, fields[i].key))
			continue;
		ret = kstrtoint(value, 10, &n);
		if (ret)
			return ret;
		spin_lock_irqsave(&rhi_lock, flags);
		WRITE_ONCE(sample.value[i], n);
		spin_unlock_irqrestore(&rhi_lock, flags);
		return 0;
	}
	return -EINVAL;
}

static ssize_t healthinfo_write(struct file *file, const char __user *buf,
				size_t count, loff_t *ppos)
{
	char record[RHI_RECORD_SIZE + 1], *value;
	size_t len;
	int ret;

	if (!count || count > RHI_RECORD_SIZE)
		return -EINVAL;
	if (copy_from_user(record, buf, count))
		return -EFAULT;
	record[count] = '\0';
	len = strlen(record);
	if (memchr_inv(record + len, 0, count - len))
		return -EINVAL;
	if (len && record[len - 1] == '\n')
		record[len - 1] = '\0';
	if (strchr(record, '\n') || strchr(record, '\r'))
		return -EINVAL;
	value = strchr(record, '=');
	if (!value || value == record)
		return -EINVAL;
	*value++ = '\0';
	ret = update_field(record, value);
	if (ret)
		return ret;
	return count;
}

static const struct proc_ops update_ops = {
	.proc_write = healthinfo_write,
};

static int __init tran_rhi_init(void)
{
	rhi_dir = proc_mkdir("tran_healthinfo", NULL);
	if (!rhi_dir)
		return -ENOMEM;
	/* The board service runs as root and opens its update file O_RDWR. */
	if (!proc_create_single("healthinfo_show", 0444, rhi_dir, healthinfo_show) ||
	    !proc_create_single("healthinfo_upload", 0444, rhi_dir, healthinfo_upload) ||
	    !proc_create("healthinfo_update_byuserspace", 0600, rhi_dir, &update_ops)) {
		proc_remove(rhi_dir);
		return -ENOMEM;
	}
	return 0;
}

static void __exit tran_rhi_exit(void)
{
	proc_remove(rhi_dir);
	memzero_explicit(&sample, sizeof(sample));
}

module_init(tran_rhi_init);
module_exit(tran_rhi_exit);

MODULE_DESCRIPTION("Transsion X6833B storage health reports");
MODULE_LICENSE("GPL");
