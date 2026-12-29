/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_TRAN_CHG_H
#define _X6833B_TRAN_CHG_H

#include <linux/types.h>

struct charger_device;

/* New typed 6.12 policy interface, never a 5.10 mtk_charger overlay. Currents
 * are uA, voltage uV, temperature degrees C; coulomb/qmax use 0.1mAh units.
 */
struct tran_charge_state {
	int soc, temperature, pcb_temperature, voltage_uv, current_ua;
	int temperature_decicelsius;
	int fg, qmax, plug_times;
	bool online, dcp, otg_active;
};

struct tran_charge_limits {
	u32 input_ua, charge_ua, cv_uv;
	bool enable;
};

struct tran_charge_request {
	unsigned int jeita_band; /* below-neg10, below-t0, t0-t1, t1-t2, t2-t3, t3-t4, above-t4 */
	unsigned int family; /* 0=wired, 1=aging/KOM, 2=wireless */
	u32 input_ua, charge_ua, cv_uv;
	int pcb_temperature;
	u32 bypass_limit_ua; /* already validated by the real bypass owner */
};

extern int g_tran_qmax, monkey_flag, tran_is_aging_mode;
int tran_charge_read_state(struct tran_charge_state *state);
int tran_charge_set_factory_limit(u32 ua, bool stop);
int tran_charge_set_otg_active(bool active);
int set_jeita_charging_current(const struct tran_charge_request *request,
			       struct tran_charge_limits *limits);
int tran_ctl_aging_capacity(struct charger_device *charger, bool enable);
int tran_chg_get_bootmode(void);
int aging_mode_setup(void);
void saletool_fg_accumulative(int fg);
int saletoll_get_addtion_time(void);

#endif
