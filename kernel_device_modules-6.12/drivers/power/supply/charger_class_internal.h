/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MTK_CHARGER_CLASS_INTERNAL_H
#define _MTK_CHARGER_CLASS_INTERNAL_H

#include "charger_class.h"

struct tran_charger_ops;

/* The public charger_device and charger_ops layouts are shared by the BSP. */
struct charger_entry {
	struct charger_device charger;
#ifdef X6833B_TRAN_CHARGER
	struct srcu_struct calls;
	const struct tran_charger_ops __rcu *extra;
#endif
};

static inline struct charger_entry *charger_to_entry(struct charger_device *charger)
{
	return container_of(charger, struct charger_entry, charger);
}

#endif
