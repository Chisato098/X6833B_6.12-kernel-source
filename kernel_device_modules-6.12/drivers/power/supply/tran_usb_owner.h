/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_TRAN_USB_OWNER_H
#define _X6833B_TRAN_USB_OWNER_H
#include <linux/types.h>

struct device;
struct module;
enum tran_usb_path { TRAN_USB_RFC = 1, TRAN_USB_HVDCP20, TRAN_USB_TC30, TRAN_USB_OTG };
struct tran_usb_lease { u64 generation; struct device *client; };

/* The actual charger/controller owns software AND hardware OVP, calibrated
 * JEITA/PCB/bypass/current policy, source/sink and normal USB arbitration.
 * Callbacks return 0/errno and must not reenter USB/RFC or take caller-held
 * algorithm locks. begin() unwinds its own failure. end() drains/restores its
 * policy state before returning. A missing provider NEVER grants permission.
 * unregister() revokes/drains its lease before provider data can be freed.
 */
struct tran_usb_guard {
	struct device *dev;
	struct module *owner;
	void *data;
	int (*begin)(void *data, struct device *client, enum tran_usb_path path, u32 uv, u32 ua);
	int (*check)(void *data, struct device *client, enum tran_usb_path path, u32 uv, u32 ua);
	int (*end)(void *data, struct device *client);
};
int tran_usb_register_guard(const struct tran_usb_guard *guard);
void tran_usb_unregister_guard(const struct tran_usb_guard *guard);
int tran_usb_claim(struct device *client, enum tran_usb_path path, u32 uv, u32 ua,
		   struct tran_usb_lease *lease);
int tran_usb_check(const struct tran_usb_lease *lease, u32 uv, u32 ua);
int tran_usb_release(struct tran_usb_lease *lease);

#endif
