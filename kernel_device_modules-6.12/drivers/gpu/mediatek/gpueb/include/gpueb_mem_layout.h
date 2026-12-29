/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _GPUEB_MEM_LAYOUT_H
#define _GPUEB_MEM_LAYOUT_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/string.h>
#else
#include <errno.h>
#include <stddef.h>
#include <string.h>
#endif

#define GPUEB_MEM_MAX_BLOCKS 20
#define GPUEB_MEM_WINDOW_START 0x40000000ULL
#define GPUEB_MEM_WINDOW_END 0x800000000ULL

struct gpueb_mem_layout {
	unsigned int count;
	struct {
		unsigned long long offset;
		unsigned long long size;
	} blocks[GPUEB_MEM_MAX_BLOCKS];
};

/*
 * Validate before allocation, publication or ioremap. Names must be complete
 * strings obtained through the OF string API. Names are indexed by block ID,
 * whereas (ID, size) rows may appear in any order. Zero-size slots are allowed.
 * Failure leaves *layout unchanged, including after a late duplicate/overflow.
 */
static inline int gpueb_build_mem_layout(unsigned long long base,
		unsigned long long size, const unsigned int *cells, size_t cell_count,
		const char *const *names, size_t name_count, struct gpueb_mem_layout *layout)
{
	struct gpueb_mem_layout next = { 0 };
	unsigned long long total = 0;
	unsigned int seen = 0, id, i, j;

	if (!layout || !cells || !names || !cell_count || cell_count % 2 ||
	    cell_count > GPUEB_MEM_MAX_BLOCKS * 2 || name_count != cell_count / 2)
		return -EINVAL;
	if (base < GPUEB_MEM_WINDOW_START || base >= GPUEB_MEM_WINDOW_END ||
	    !size || size > GPUEB_MEM_WINDOW_END - base)
		return -ERANGE;
	next.count = cell_count / 2;
	for (i = 0; i < next.count; i++) {
		if (!names[i] || !names[i][0])
			return -EINVAL;
		for (j = 0; j < i; j++)
			if (!strcmp(names[i], names[j]))
				return -EINVAL;
		id = cells[i * 2];
		if (id >= next.count || (seen & (1U << id)))
			return -EINVAL;
		seen |= 1U << id;
		next.blocks[id].size = cells[i * 2 + 1];
	}
	for (i = 0; i < next.count; i++) {
		if (next.blocks[i].size > size - total)
			return -E2BIG;
		next.blocks[i].offset = total;
		total += next.blocks[i].size;
	}
	if (!total)
		return -EINVAL;
	*layout = next;
	return 0;
}

#endif
