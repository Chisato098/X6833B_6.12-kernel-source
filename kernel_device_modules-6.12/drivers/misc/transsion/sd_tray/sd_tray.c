// SPDX-License-Identifier: GPL-2.0-only
/* X6833B: publish the removable host's last card-detect result to factory. */
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>

#include "sd_tray.h"

static struct proc_dir_entry *tray_entry;
static bool tray_inserted;

void tran_get_sd_tray_insert_status(u8 inserted)
{
	WRITE_ONCE(tray_inserted, !!inserted);
}
EXPORT_SYMBOL(tran_get_sd_tray_insert_status);

static int sd_tray_show(struct seq_file *seq, void *unused)
{
	seq_printf(seq, "sd_tray insert:%u\n", (unsigned int)READ_ONCE(tray_inserted));
	return 0;
}

static int __init sd_tray_init(void)
{
	tray_entry = proc_create_single("sd_tray", 0444, NULL, sd_tray_show);
	return tray_entry ? 0 : -ENOMEM;
}

static void __exit sd_tray_exit(void)
{
	proc_remove(tray_entry);
}

module_init(sd_tray_init);
module_exit(sd_tray_exit);

MODULE_DESCRIPTION("Transsion X6833B SD tray status");
MODULE_LICENSE("GPL");
