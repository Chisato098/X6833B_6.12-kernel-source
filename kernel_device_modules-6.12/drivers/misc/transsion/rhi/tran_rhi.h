/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _TRANSSION_RHI_H
#define _TRANSSION_RHI_H

/* Last values supplied by the board's storage health service. */
int get_rom_life_time(void);
int get_rom_avg_erase_tlc(void);
int get_total_gc_count(void);

#endif
