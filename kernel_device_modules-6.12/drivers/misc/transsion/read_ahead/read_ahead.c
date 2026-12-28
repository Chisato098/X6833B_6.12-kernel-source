// SPDX-License-Identifier: GPL-2.0-only
/* Optional X6833B file read-ahead policy for Android's 6.12 folio API. */
#include <linux/module.h>
#include <linux/pagemap.h>
#include <linux/tracepoint.h>
#include <trace/hooks/mm.h>
#include "window.h"

static atomic64_t reduced = ATOMIC64_INIT(0);
static atomic64_t prefetched = ATOMIC64_INIT(0);

static int show_count(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf, "%lld\n", atomic64_read(kp->arg));
}

static const struct kernel_param_ops count_ops = { .get = show_count };
module_param_cb(windows_reduced, &count_ops, &reduced, 0444);
module_param_cb(prefetched_pages, &count_ops, &prefetched, 0444);

static void tune(void *data, struct readahead_control *rac, unsigned long *max_pages)
{
	struct inode *inode = rac->mapping->host;
	unsigned long pages;
	loff_t size;

	if (!inode || !S_ISREG(inode->i_mode) || !*max_pages)
		return;
	size = i_size_read(inode);
	if (size <= 0)
		return;
	pages = tran_window(size, *max_pages);
	if (pages < *max_pages) {
		*max_pages = pages;
		atomic64_inc(&reduced);
	}
}

static void account(void *data, struct folio *folio, struct address_space *mapping)
{
	if (mapping->host && S_ISREG(mapping->host->i_mode))
		atomic64_add(folio_nr_pages(folio), &prefetched);
}

static int __init read_ahead_init(void)
{
	int ret;

	if (PAGE_SIZE != 4096)
		return -EOPNOTSUPP;
	ret = register_trace_android_vh_ra_tuning_max_page(tune, NULL);
	if (ret)
		return ret;
	ret = register_trace_android_vh_readahead_add_folio(account, NULL);
	if (ret) {
		unregister_trace_android_vh_ra_tuning_max_page(tune, NULL);
		tracepoint_synchronize_unregister();
	}
	return ret;
}

static void __exit read_ahead_exit(void)
{
	unregister_trace_android_vh_readahead_add_folio(account, NULL);
	unregister_trace_android_vh_ra_tuning_max_page(tune, NULL);
	tracepoint_synchronize_unregister();
}

module_init(read_ahead_init);
module_exit(read_ahead_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Transsion X6833B size-based read-ahead limits");
