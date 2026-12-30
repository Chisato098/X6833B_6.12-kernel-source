/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_GC_H
#define _X6833B_GC_H

/* The coordinator must hold no FS, display or device lock while calling. */
int x6833b_gc_start(u8 *lifetime);
int x6833b_gc_stop(void);
int x6833b_gc_status(u32 *status);

#endif
