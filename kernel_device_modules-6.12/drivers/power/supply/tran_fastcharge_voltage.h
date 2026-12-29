/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _TRAN_FASTCHARGE_VOLTAGE_H
#define _TRAN_FASTCHARGE_VOLTAGE_H

#include <linux/atomic.h>
#include <linux/mutex.h>
#include <linux/wait.h>

#include "charger_class.h"

enum tran_fc_protocol {
	TRAN_FC_HVDCP20,
	TRAN_FC_TC30,
};

/*
 * Voltage-transaction component, NOT a charger algorithm or a policy provider.
 *
 * The owner must serialize its charging policy/USB mux ownership across calls.
 * check() must revalidate DCP/cable presence, JEITA/PCB/current/battery/bypass
 * gates, USB ownership AND both hardware/software overvoltage protection for
 * target_uv. It must return an error if any supplier/status is unavailable.
 * This component never disables OVP, sets current limits or invents properties.
 * check() may sleep, but must not call back into this component except cancel().
 *
 * secondary is optional, dpdm defaults to primary. init() takes device refs;
 * exit() cancels/drains requests, resets an engaged adapter, then drops refs.
 * The owner must stop new calls before exit() and keep policy_data alive until
 * exit() returns. cancel() can run in atomic context while a request is alive.
 */
struct tran_fc_voltage {
	struct mutex lock;
	wait_queue_head_t wait;
	atomic64_t generation;
	atomic_t stopping;
	struct charger_device *primary;
	struct charger_device *secondary;
	struct charger_device *dpdm;
	int (*check)(void *policy_data, unsigned int target_uv);
	void *policy_data;
	enum tran_fc_protocol protocol;
	bool engaged;
	/* Separate cleanup/disable errors never replace the original request error. */
	int cleanup_error;
	int disable_error;
};

int tran_fc_voltage_init(struct tran_fc_voltage *fc,
		struct charger_device *primary, struct charger_device *secondary,
		struct charger_device *dpdm,
		int (*check)(void *policy_data, unsigned int target_uv), void *policy_data);
int tran_fc_voltage_request(struct tran_fc_voltage *fc, enum tran_fc_protocol protocol);
int tran_fc_voltage_reset(struct tran_fc_voltage *fc);
void tran_fc_voltage_cancel(struct tran_fc_voltage *fc);
int tran_fc_voltage_exit(struct tran_fc_voltage *fc);

#endif
