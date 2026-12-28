/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_RA_WINDOW_H
#define _X6833B_RA_WINDOW_H

/* V908 getTuningMaxPage: inclusive upper bounds from 32 KiB to 1 MiB.
 * A lower limit from the caller or backing device always takes precedence.
 */
static inline unsigned long tran_window(unsigned long long bytes, unsigned long limit)
{
	unsigned long pages = 4;

	while (pages < 256 && bytes > pages * 8192)
		pages <<= 1;
	return pages < limit ? pages : limit;
}

#endif
