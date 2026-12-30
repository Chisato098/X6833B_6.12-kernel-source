/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef X6833B_LOOK_WINDOW_H
#define X6833B_LOOK_WINDOW_H

/* Page indices within the current PMD, [first, last). */
static inline void look_window(unsigned long addr, unsigned long *first,
			       unsigned long *last)
{
	if (*last - *first <= 32)
		return;
	if (addr - *first < 16)
		*last = *first + 32;
	else if (*last - addr < 16)
		*first = *last - 32;
	else {
		*first = addr - 16;
		*last = addr + 16;
	}
}

#endif
