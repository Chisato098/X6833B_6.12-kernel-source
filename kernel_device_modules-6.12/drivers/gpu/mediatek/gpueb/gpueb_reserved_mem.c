// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2019 MediaTek Inc.
 */

/**
 * @file    gpueb_reserved_mem.c
 * @brief   Reserved memory info init for GPUEB
 */

#include <linux/io.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>

#include "gpueb_helper.h"
#include "gpueb_reserved_mem.h"
#include "gpueb_mem_layout.h"

phys_addr_t gpueb_mem_base_phys;
phys_addr_t gpueb_mem_base_virt;
phys_addr_t gpueb_mem_size;
int gpueb_mem_num;

struct gpueb_reserve_mblock *gpueb_reserve_mblock_ary;
const char *gpueb_reserve_mblock_ary_name[GPUEB_MEM_MAX_BLOCKS];
static DEFINE_MUTEX(gpueb_mem_init_lock);

int gpueb_reserve_mem_of_init(struct reserved_mem *rmem)
{
	gpueb_log_d(GPUEB_TAG, "%pa %pa", &rmem->base, &rmem->size);
	gpueb_mem_base_phys = (phys_addr_t) rmem->base;
	gpueb_mem_size = (phys_addr_t) rmem->size;

	return 0;
}
RESERVEDMEM_OF_DECLARE(gpueb_reserve_mem_init,
		GPUEB_MEM_RESERVED_KEY, gpueb_reserve_mem_of_init);

phys_addr_t gpueb_get_reserve_mem_phys(unsigned int id)
{
	if (id >= smp_load_acquire(&gpueb_mem_num)) {
		gpueb_log_d(GPUEB_TAG, "no reserve memory for %d", id);
		return 0;
	} else
		return gpueb_reserve_mblock_ary[id].start_phys;
}
EXPORT_SYMBOL_GPL(gpueb_get_reserve_mem_phys);

phys_addr_t gpueb_get_reserve_mem_virt(unsigned int id)
{
	if (id >= smp_load_acquire(&gpueb_mem_num)) {
		gpueb_log_d(GPUEB_TAG, "no reserve memory for %d", id);
		return 0;
	} else
		return gpueb_reserve_mblock_ary[id].start_virt;
}
EXPORT_SYMBOL_GPL(gpueb_get_reserve_mem_virt);

phys_addr_t gpueb_get_reserve_mem_size(unsigned int id)
{
	if (id >= smp_load_acquire(&gpueb_mem_num)) {
		gpueb_log_d(GPUEB_TAG, "no reserve memory for %d", id);
		return 0;
	} else
		return gpueb_reserve_mblock_ary[id].size;
}
EXPORT_SYMBOL_GPL(gpueb_get_reserve_mem_size);

static int gpueb_mem_id_by_name(const char *name)
{
	unsigned int i, count = smp_load_acquire(&gpueb_mem_num);

	if (!name)
		return -ENOENT;
	for (i = 0; i < count; i++)
		if (!strcmp(gpueb_reserve_mblock_ary_name[i], name))
			return i;
	return -ENOENT;
}

phys_addr_t gpueb_get_reserve_mem_phys_by_name(char *mem_id_name)
{
	int id = gpueb_mem_id_by_name(mem_id_name);

	return id < 0 ? 0 : gpueb_get_reserve_mem_phys(id);
}
EXPORT_SYMBOL_GPL(gpueb_get_reserve_mem_phys_by_name);

phys_addr_t gpueb_get_reserve_mem_virt_by_name(char *mem_id_name)
{
	int id = gpueb_mem_id_by_name(mem_id_name);

	return id < 0 ? 0 : gpueb_get_reserve_mem_virt(id);
}
EXPORT_SYMBOL_GPL(gpueb_get_reserve_mem_virt_by_name);

phys_addr_t gpueb_get_reserve_mem_size_by_name(char *mem_id_name)
{
	int id = gpueb_mem_id_by_name(mem_id_name);

	return id < 0 ? 0 : gpueb_get_reserve_mem_size(id);
}
EXPORT_SYMBOL_GPL(gpueb_get_reserve_mem_size_by_name);

int gpueb_reserved_mem_init(struct platform_device *pdev)
{
	struct gpueb_mem_layout layout;
	struct gpueb_reserve_mblock *blocks = NULL;
	const char *names[GPUEB_MEM_MAX_BLOCKS];
	char *owned_names[GPUEB_MEM_MAX_BLOCKS] = { 0 };
	u32 cells[GPUEB_MEM_MAX_BLOCKS * MEMORY_TBL_ELEM_NUM];
	struct device_node *np;
	const char *table, *name_table;
	u64 base, size;
	void __iomem *mapping;
	unsigned int i;
	int count, ret;
	bool legacy;

	if (!pdev || !pdev->dev.of_node)
		return -EINVAL;
	np = pdev->dev.of_node;
	mutex_lock(&gpueb_mem_init_lock);
	if (gpueb_mem_num) {
		ret = -EBUSY;
		goto out;
	}
	base = gpueb_mem_base_phys;
	size = gpueb_mem_size;
	/* Do not silently combine half a DT override with an earlier reservation. */
	if (of_find_property(np, "gpueb_mem_addr", NULL) ||
	    of_find_property(np, "gpueb_mem_size", NULL)) {
		ret = of_property_read_u64(np, "gpueb_mem_addr", &base);
		if (ret)
			goto out;
		ret = of_property_read_u64(np, "gpueb_mem_size", &size);
		if (ret)
			goto out;
	}
	legacy = of_find_property(np, "gpueb_mem_table", NULL);
	if (legacy && of_find_property(np, "gpueb-mem-table", NULL)) {
		ret = -EINVAL;
		goto out;
	}
	table = legacy ? "gpueb_mem_table" : "gpueb-mem-table";
	name_table = legacy ? "gpueb_mem_name_table" : "gpueb-mem-name-table";
	count = of_property_count_u32_elems(np, table);
	if (count <= 0 || count % MEMORY_TBL_ELEM_NUM || count > ARRAY_SIZE(cells)) {
		ret = count < 0 ? count : -EINVAL;
		goto out;
	}
	if (of_property_count_strings(np, name_table) != count / MEMORY_TBL_ELEM_NUM) {
		ret = -EINVAL;
		goto out;
	}
	ret = of_property_read_u32_array(np, table, cells, count);
	if (ret)
		goto out;
	ret = of_property_read_string_array(np, name_table, names, count / MEMORY_TBL_ELEM_NUM);
	if (ret != count / MEMORY_TBL_ELEM_NUM) {
		ret = ret < 0 ? ret : -EINVAL;
		goto out;
	}
	ret = gpueb_build_mem_layout(base, size, cells, count, names, ret, &layout);
	if (ret)
		goto out;
	blocks = kcalloc(layout.count, sizeof(*blocks), GFP_KERNEL);
	if (!blocks) {
		ret = -ENOMEM;
		goto out;
	}
	for (i = 0; i < layout.count; i++) {
		owned_names[i] = kstrdup(names[i], GFP_KERNEL);
		if (!owned_names[i]) {
			ret = -ENOMEM;
			goto free;
		}
	}
	/* Every row/range/name is validated before the first mapping attempt. */
	mapping = ioremap_wc(base, size);
	if (!mapping) {
		ret = -ENOMEM;
		goto free;
	}
	for (i = 0; i < layout.count; i++) {
		blocks[i].num = i;
		blocks[i].start_phys = base + layout.blocks[i].offset;
		blocks[i].start_virt = (unsigned long)mapping + layout.blocks[i].offset;
		blocks[i].size = layout.blocks[i].size;
		gpueb_reserve_mblock_ary_name[i] = owned_names[i];
	}
	gpueb_mem_base_phys = base;
	gpueb_mem_size = size;
	gpueb_mem_base_virt = (unsigned long)mapping;
	gpueb_reserve_mblock_ary = blocks;
	/* Readers must not see a nonzero count with uninitialized table pointers. */
	smp_store_release(&gpueb_mem_num, layout.count);
	ret = 0;
	goto out;
free:
	for (i = 0; i < ARRAY_SIZE(owned_names); i++)
		kfree(owned_names[i]);
	kfree(blocks);
out:
	mutex_unlock(&gpueb_mem_init_lock);
	return ret;
}
