/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_GC_H
#define _X6833B_GC_H

/* Separate on-boot insmod actions can run in either order. Publish the
 * controller operations through a platform device, with a synchronous
 * unbind before the provider starts tearing down its state.
 */
#define X6833B_GC_SERVICE "x6833b-ufs-maintenance"
struct x6833b_gc_ops {
	int (*start)(u8 *lifetime);
	int (*stop)(void);
	int (*status)(u32 *status);
};

#endif
