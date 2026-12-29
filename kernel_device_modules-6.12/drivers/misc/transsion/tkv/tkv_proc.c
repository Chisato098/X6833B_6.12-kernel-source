// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2024 Transsion Inc.
 *
 * X6833B adaptation of the GPL X6871 TKV reconstruction in
 * ramabondanp/alps-kernel_device_modules@701c96fc85841ce37b66dade93104088e3b037e5.
 * Both V908 modules use the same bootloader region but have separate proc
 * entries and inversion state.
 */
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kstrtox.h>
#include <linux/module.h>
#include <linux/of_address.h>
#include <linux/of_reserved_mem.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/sizes.h>
#include <linux/string.h>

#include "tkv_cmdline.h"

#define TKV_BASE	0xffff7000ULL
#define TKV_SIZE	SZ_32K
#define TKV_FIELD_MAX	91

static struct proc_dir_entry *tkv_entry;
static char tkv_data[TKV_SIZE];
static int inversion;

/* The address comes from the fixed V908/115SP08 reservation. The command
 * line may confirm it, but can never choose a different mapping.
 */
static bool __init tkv_reserved_region(void)
{
	struct device_node *np;
	struct reserved_mem *rmem;
	struct resource res;
	const char *model, *args;
	bool valid;

	if (!of_machine_is_compatible("mediatek,MT6789") ||
	    of_property_read_string(of_root, "model-external-name", &model) ||
	    !of_chosen || of_property_read_string(of_chosen, "bootargs", &args) ||
	    !tkv_identity_match(model, args)) {
		pr_err("TKV: unsupported board identity or boot argument\n");
		return false;
	}
	np = of_find_node_by_path("/reserved-memory/mblock-14-tkv-reserved");
	if (!np) {
		pr_err("TKV: bootloader reservation is missing\n");
		return false;
	}
	rmem = of_reserved_mem_lookup(np);
	/* LK creates a plain reserved-memory node, without a compatible string.
	 * Still reject an explicit different binding, a managed pool, or any
	 * change to the fixed address, size, no-map and non-reusable contract.
	 */
	valid = rmem && !rmem->ops && rmem->base == TKV_BASE && rmem->size == TKV_SIZE &&
		of_device_is_available(np) &&
		(!of_find_property(np, "compatible", NULL) ||
		 of_device_is_compatible(np, "mediatek,tkv-reserved")) &&
		of_property_read_bool(np, "no-map") && !of_property_read_bool(np, "reusable") &&
		of_property_count_u32_elems(np, "reg") == 4 &&
		!of_address_to_resource(np, 0, &res) && res.start == rmem->base &&
		resource_size(&res) == rmem->size;
	of_node_put(np);
	if (!valid)
		pr_err("TKV: incompatible bootloader reservation\n");
	return valid;
}

static int tkv_show(struct seq_file *seq, void *unused)
{
	static const char hidden[] = "ro.bootimage.build.fingerprint";
	const char *p = tkv_data, *end = tkv_data + sizeof(tkv_data);

	while (p < end && *p) {
		const char *key = p, *eq;
		size_t len = strnlen(p, end - p);
		size_t klen, vlen;

		if (len == end - p)
			break;
		p += len + 1;
		eq = memchr(key, '=', len);
		if (!eq || memchr(key, '\n', len) || memchr(key, '\r', len))
			continue;
		klen = eq - key;
		vlen = len - klen - 1;
		if (!klen || !vlen || klen > TKV_FIELD_MAX || vlen > TKV_FIELD_MAX)
			continue;
		if (klen == sizeof(hidden) - 1 && !memcmp(key, hidden, klen))
			continue;
		seq_write(seq, key, len);
		seq_putc(seq, '\n');
	}
	return 0;
}

static int tkv_open(struct inode *inode, struct file *file)
{
	return single_open(file, tkv_show, NULL);
}

static ssize_t tkv_write(struct file *file, const char __user *buf, size_t count,
			 loff_t *ppos)
{
	unsigned long long val;
	int ret;

	if (!count || count > 63)
		return -EINVAL;
	ret = kstrtoull_from_user(buf, count, 10, &val);
	if (ret)
		return ret == -EFAULT ? ret : -EINVAL;
	/* This command changes only the per-module value, never the boot data. */
	WRITE_ONCE(inversion, (int)val);
	return count;
}

static const struct proc_ops tkv_ops = {
	.proc_open	= tkv_open,
	.proc_read	= seq_read,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
	.proc_write	= tkv_write,
};

static int __init tkv_init(void)
{
	void *region;

	if (!tkv_reserved_region())
		return -ENODEV;
	region = memremap(TKV_BASE, TKV_SIZE, MEMREMAP_WB);
	if (!region)
		return -ENOMEM;
	memcpy(tkv_data, region, sizeof(tkv_data));
	memunmap(region);

	/* Same proc mode as proc_create(..., 0, ...) on V908. */
	tkv_entry = proc_create(KBUILD_MODNAME, 0444, NULL, &tkv_ops);
	if (!tkv_entry) {
		memzero_explicit(tkv_data, sizeof(tkv_data));
		return -ENOMEM;
	}
	return 0;
}

static void __exit tkv_exit(void)
{
	proc_remove(tkv_entry);
	memzero_explicit(tkv_data, sizeof(tkv_data));
}

module_init(tkv_init);
module_exit(tkv_exit);

MODULE_DESCRIPTION("Transsion X6833B bootloader TKV snapshot");
MODULE_LICENSE("GPL");
