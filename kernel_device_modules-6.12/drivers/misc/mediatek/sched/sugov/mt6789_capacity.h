/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MT6789_CAPACITY_H
#define _MT6789_CAPACITY_H

#include <linux/cpumask.h>
#include <linux/ioport.h>

struct pd_capacity_info {
	int nr_caps;
	unsigned int *util_opp;
	unsigned int *util_freq;
	unsigned long *caps;
	struct cpumask cpus;
};

#ifdef MT6789_LEGACY_EAS
int mt6789_prepare_capacity(struct pd_capacity_info **table, int *count,
			    const struct resource *csram);
void mt6789_release_capacity(bool rollback);
void mt6789_release_opp(void);
void mt6789_opp_ready(void);
#endif

#endif
