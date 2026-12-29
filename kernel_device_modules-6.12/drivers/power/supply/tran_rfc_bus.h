/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_TRAN_RFC_BUS_H
#define _X6833B_TRAN_RFC_BUS_H

#include <linux/types.h>

struct device;
struct module;

/* The actual adapter/USB policy owner must grant an exclusive, sleepable
 * communication lease, enforce factory output-off and physical protection
 * decisions, and restore normal USB on release. Zero targets mean read/control
 * operations, NOT permission for an arbitrary high-voltage request. A failed
 * acquire must unwind its own partial ownership before returning. No owner
 * means -ENODEV, never unconditional permission. Callbacks return 0 or errno.
 *
 * Storage remains valid until unregister returns. Callbacks must not call back
 * into RFC or take a lock held by any RFC caller. Unregister drains transactions
 * before owner data is freed; module references cover callback execution.
 */
struct tran_rfc_bus_owner {
	struct device *dev;
	struct module *owner;
	void *data;
	int (*acquire)(void *data, struct device *client, u32 mv, u32 ma);
	int (*release)(void *data, struct device *client);
};

int tran_rfc_register_bus_owner(const struct tran_rfc_bus_owner *owner);
void tran_rfc_unregister_bus_owner(const struct tran_rfc_bus_owner *owner);

#endif
