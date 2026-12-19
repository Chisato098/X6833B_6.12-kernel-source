/* SPDX-License-Identifier: GPL-2.0 */
/* SC8548 side of the RFC fast-charge protocol: adapter detection on D+/D- and the I2C <-> D+/D- bridge. */
#ifndef SC8548_RFC_H
#define SC8548_RFC_H

struct charger_device;

int sc8548_rfc_detect(struct charger_device *chg_dev);
int sc8548_rfc_reset(struct charger_device *chg_dev);
int sc8548_rfc_bridge_begin(struct charger_device *chg_dev);
void sc8548_rfc_bridge_end(struct charger_device *chg_dev);

#endif
