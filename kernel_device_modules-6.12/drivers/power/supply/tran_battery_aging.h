/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _TRAN_BATTERY_AGING_H
#define _TRAN_BATTERY_AGING_H

#include <linux/types.h>

struct device;
struct module;

/* Do not transplant the old charger's private struct or vendor property IDs.
 * A real policy/gauge owner supplies its measured values through this typed
 * interface, using the stock CAR (0.1 mAh) and Qmax (mAh) units. No source means -ENODEV.
 */
struct tran_aging_snapshot {
	int qmax;
	int plug_times;
	int charger_type;
};

struct tran_aging_source {
	struct device *dev;
	struct module *owner;
	void *data;
	int (*snapshot)(void *data, struct tran_aging_snapshot *state);
};

/* Source storage/data must remain valid until unregister returns. The snapshot
 * callback runs in process context under the aging lock: never call back into
 * this interface or acquire a lock held by an aging-interface caller. The
 * source owner must unregister on probe failure and before releasing its data.
 */
int tran_aging_register_source(const struct tran_aging_source *source);
void tran_aging_unregister_source(const struct tran_aging_source *source);
/* Stock argument order: temperature(C), SOC(%), fuel-gauge coulomb counter. */
void battery_fg_aging(int temperature, int soc, int fg);

#endif
