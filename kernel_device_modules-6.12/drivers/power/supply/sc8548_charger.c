// SPDX-License-Identifier: GPL-2.0
/*
 * Southchip SC8548 2:1 Divider Charger Driver for MediaTek 6.12
 * Reconstructed with exact register map & init sequence from itel RS4 (S666LN) 5.10 sc8548_charger.ko.
 */

#include <linux/types.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/i2c.h>
#include <linux/slab.h>
#include <linux/delay.h>
#include <linux/mutex.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/kthread.h>
#include <linux/power_supply.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/of_gpio.h>
#include <linux/gpio.h>

#include "charger_class.h"
#include "sc8548_rfc.h"

/* SC8548 Register Map (exact from RS4 5.10 sc8548_charger.ko disassembly) */
#define SC8548_REG_VBATOVP		0x00
#define SC8548_REG_IBATOCP		0x01
#define SC8548_REG_VACOVP		0x02
#define SC8548_REG_VDROPOVP		0x03
#define SC8548_REG_VBUSOVP		0x04
#define SC8548_REG_IBUSOCP		0x05
#define SC8548_REG_06			0x06
#define SC8548_REG_CTRL1		0x07
#define SC8548_REG_CTRL2		0x08
#define SC8548_REG_CTRL3		0x09
#define SC8548_REG_0A			0x0A
#define SC8548_REG_0B			0x0B
#define SC8548_REG_0C			0x0C
#define SC8548_REG_0D			0x0D
#define SC8548_REG_FLTSTAT		0x0E
#define SC8548_REG_FLTFLAG		0x0F
#define SC8548_REG_ADCCTRL		0x11
#define SC8548_REG_ADCEN		0x12
#define SC8548_REG_IBUSADC_H		0x13
#define SC8548_REG_VBUSADC_H		0x15
#define SC8548_REG_VACADC_H		0x17
#define SC8548_REG_VOUTADC_H		0x19
#define SC8548_REG_VBATADC_H		0x1B
#define SC8548_REG_IBATADC_H		0x1D
#define SC8548_REG_TDIEADC_H		0x1F
#define SC8548_REG_DPDM1		0x21
#define SC8548_REG_DPDM2		0x22
#define SC8548_REG_DPDM3		0x23
#define SC8548_REG_DEVICE_ID		0x36
#define SC8548_REG_3A			0x3A
#define SC8548_REG_3B			0x3B
#define SC8548_REG_3D			0x3D

#define SC8548_DEVICE_ID		0x49
#define SC8549_DEVICE_ID		0x66

/* Bit fields */
#define SC8548_VBATOVP_DIS_MASK		0x80
#define SC8548_VBATOVP_MASK		0x3F
#define SC8548_VBATOVP_BASE		3500
#define SC8548_VBATOVP_STEP		25
#define SC8548_VBATOVP_MAX		5075

#define SC8548_IBATOCP_DIS_MASK		0x80
#define SC8548_IBATOCP_MASK		0x3F
#define SC8548_IBATOCP_BASE		2000
#define SC8548_IBATOCP_STEP		100
#define SC8548_IBATOCP_MAX		8300

#define SC8548_VACOVP_MASK		0xFF
#define SC8548_VACOVP_BASE		11000
#define SC8548_VACOVP_STEP		1000

#define SC8548_VBUSOVP_DIS_MASK		0x80
#define SC8548_VBUSOVP_MASK		0x7F
#define SC8548_VBUSOVP_BASE		6000
#define SC8548_VBUSOVP_STEP		50
#define SC8548_VBUSOVP_MAX		12350

#define SC8548_IBUSOCP_UCP_DIS_MASK	0x80
#define SC8548_IBUSOCP_DIS_MASK		0x40
#define SC8548_IBUSOCP_MASK		0x0F
#define SC8548_IBUSOCP_BASE		1200
#define SC8548_IBUSOCP_STEP		300
#define SC8548_IBUSOCP_MAX		5700

#define SC8548_CHG_EN_MASK		0x80
#define SC8548_WDT_MASK			0x60
#define SC8548_WDT_DIS_VAL		0x40
#define SC8548_ADC_EN_MASK		0x80

enum sc8548_adc_ch {
	SC8548_ADC_IBUS = 0,
	SC8548_ADC_VBUS = 1,
	SC8548_ADC_VAC  = 2,
	SC8548_ADC_VOUT = 3,
	SC8548_ADC_VBAT = 4,
	SC8548_ADC_IBAT = 5,
	SC8548_ADC_TDIE = 6,
	SC8548_ADC_MAX,
};

/* Accuracy table from 5.10 .rodata+0x1870 */
static const u32 sc8548_adc_acc[SC8548_ADC_MAX] = {
	150000,	/* IBUS */
	35000,	/* VBUS */
	35000,	/* VAC */
	20000,	/* VOUT */
	20000,	/* VBAT */
	200000,	/* IBAT */
	4,	/* TDIE */
};

struct sc8548_cfg {
	bool bat_ovp_disable;
	bool bus_ovp_disable;
	bool bus_ocp_disable;
	u32 bat_ovp_th;
	u32 bat_ocp_th;
	u32 ac_ovp_th;
	u32 bus_ovp_th;
	u32 bus_ocp_th;
	u32 sense_r_mohm;
};

struct sc8548_chip {
	struct device *dev;
	struct i2c_client *client;
	struct mutex i2c_rw_lock;
	struct mutex irq_complete;
	bool rfc_ready;		/* D+/D- confirmed as an RFC adapter: pass-through allowed */

	u8 dev_id;
	bool is_master;
	struct sc8548_cfg cfg;
	const char *chg_name;
	int irq_gpio;
	int irq;

	struct charger_device *chg_dev;
	struct charger_properties chg_props;

	struct power_supply *psy;
	struct power_supply_desc psy_desc;

	bool chg_enabled;
};

static const struct charger_ops sc8548_chg_ops;

static int sc8548_read_byte(struct sc8548_chip *sc, u8 reg, u8 *data)
{
	s32 ret;
	int retry = 21;

	mutex_lock(&sc->i2c_rw_lock);
	ret = i2c_smbus_read_byte_data(sc->client, reg);
	while (ret < 0 && retry--) {
		udelay(1000);
		ret = i2c_smbus_read_byte_data(sc->client, reg);
	}
	mutex_unlock(&sc->i2c_rw_lock);
	if (ret < 0) {
		dev_err(sc->dev, "i2c read 0x%02x failed: %d\n", reg, ret);
		return ret;
	}
	*data = (u8)ret;
	return 0;
}

static int sc8548_write_byte(struct sc8548_chip *sc, u8 reg, u8 data)
{
	s32 ret;
	int retry = 21;

	mutex_lock(&sc->i2c_rw_lock);
	ret = i2c_smbus_write_byte_data(sc->client, reg, data);
	while (ret < 0 && retry--) {
		udelay(1000);
		ret = i2c_smbus_write_byte_data(sc->client, reg, data);
	}
	mutex_unlock(&sc->i2c_rw_lock);
	if (ret < 0)
		dev_err(sc->dev, "i2c write 0x%02x=0x%02x failed: %d\n", reg, data, ret);
	return ret;
}

static int sc8548_update_bits(struct sc8548_chip *sc, u8 reg, u8 mask, u8 data)
{
	s32 ret;
	u8 tmp;
	int retry;

	mutex_lock(&sc->i2c_rw_lock);
	ret = i2c_smbus_read_byte_data(sc->client, reg);
	retry = 21;
	while (ret < 0 && retry--) {
		udelay(1000);
		ret = i2c_smbus_read_byte_data(sc->client, reg);
	}
	if (ret < 0) {
		dev_err(sc->dev, "i2c read 0x%02x failed: %d\n", reg, ret);
		goto out;
	}
	tmp = ((u8)ret & ~mask) | (data & mask);
	ret = i2c_smbus_write_byte_data(sc->client, reg, tmp);
	retry = 21;
	while (ret < 0 && retry--) {
		udelay(1000);
		ret = i2c_smbus_write_byte_data(sc->client, reg, tmp);
	}
	if (ret < 0)
		dev_err(sc->dev, "i2c write 0x%02x=0x%02x failed: %d\n", reg, tmp, ret);
out:
	mutex_unlock(&sc->i2c_rw_lock);
	return ret < 0 ? ret : 0;
}

static int sc8548_read_word_be(struct sc8548_chip *sc, u8 reg, u16 *val)
{
	s32 ret;
	int retry = 21;

	mutex_lock(&sc->i2c_rw_lock);
	ret = i2c_smbus_read_word_data(sc->client, reg);
	while (ret < 0 && retry--) {
		udelay(1000);
		ret = i2c_smbus_read_word_data(sc->client, reg);
	}
	mutex_unlock(&sc->i2c_rw_lock);
	if (ret < 0)
		return ret;
	*val = swab16((u16)ret);
	return 0;
}

static int sc8548_set_batovp_th(struct sc8548_chip *sc, u32 mv)
{
	u8 val;

	if (mv < SC8548_VBATOVP_BASE)
		mv = SC8548_VBATOVP_BASE;
	else if (mv > SC8548_VBATOVP_MAX)
		mv = SC8548_VBATOVP_MAX;
	val = (mv - SC8548_VBATOVP_BASE) / SC8548_VBATOVP_STEP;
	return sc8548_update_bits(sc, SC8548_REG_VBATOVP, SC8548_VBATOVP_MASK, val);
}

static int sc8548_set_batocp_th(struct sc8548_chip *sc, u32 ma)
{
	u8 val;

	if (ma < SC8548_IBATOCP_BASE)
		ma = SC8548_IBATOCP_BASE;
	val = (ma - SC8548_IBATOCP_BASE) / SC8548_IBATOCP_STEP;
	return sc8548_update_bits(sc, SC8548_REG_IBATOCP, SC8548_IBATOCP_MASK, val);
}

static int sc8548_set_acovp_th(struct sc8548_chip *sc, u32 mv)
{
	u8 val;

	if (mv < SC8548_VACOVP_BASE)
		mv = SC8548_VACOVP_BASE;
	val = (mv - SC8548_VACOVP_BASE) / SC8548_VACOVP_STEP;
	return sc8548_update_bits(sc, SC8548_REG_VACOVP, SC8548_VACOVP_MASK, val);
}

static int sc8548_set_busovp_th(struct sc8548_chip *sc, u32 mv)
{
	u8 val;

	if (mv < SC8548_VBUSOVP_BASE)
		mv = SC8548_VBUSOVP_BASE;
	else if (mv > SC8548_VBUSOVP_MAX)
		mv = SC8548_VBUSOVP_MAX;
	val = (mv - SC8548_VBUSOVP_BASE) / SC8548_VBUSOVP_STEP;
	return sc8548_update_bits(sc, SC8548_REG_VBUSOVP, SC8548_VBUSOVP_MASK, val);
}

static int sc8548_set_busocp_th(struct sc8548_chip *sc, u32 ma)
{
	u8 val;

	if (ma < SC8548_IBUSOCP_BASE)
		ma = SC8548_IBUSOCP_BASE;
	else if (ma > SC8548_IBUSOCP_MAX)
		ma = SC8548_IBUSOCP_MAX;
	val = DIV_ROUND_UP(ma - SC8548_IBUSOCP_BASE, SC8548_IBUSOCP_STEP);
	return sc8548_update_bits(sc, SC8548_REG_IBUSOCP, SC8548_IBUSOCP_MASK, val);
}

/* Exact sequence from RS4 5.10 sc8548_init_device (0x1620..0x1cc4) */
static int sc8548_init_device(struct sc8548_chip *sc)
{
	/* Disable WDT (REG 0x07 = 0x40, CHG_EN=0, bits[3:0]=0), clear REG 0x09 */
	sc8548_write_byte(sc, SC8548_REG_CTRL1, SC8548_WDT_DIS_VAL);
	sc8548_write_byte(sc, SC8548_REG_CTRL3, 0x00);

	if (sc->dev_id == SC8548_DEVICE_ID)
		sc8548_update_bits(sc, SC8548_REG_CTRL2, 0xE0, 0x80);
	else if (sc->dev_id == SC8549_DEVICE_ID)
		sc8548_update_bits(sc, SC8548_REG_CTRL2, 0xE0, 0xE0);

	/* Protection enables & thresholds */
	sc8548_update_bits(sc, SC8548_REG_VBATOVP, SC8548_VBATOVP_DIS_MASK,
			   sc->cfg.bat_ovp_disable ? SC8548_VBATOVP_DIS_MASK : 0);
	sc8548_update_bits(sc, SC8548_REG_VBUSOVP, SC8548_VBUSOVP_DIS_MASK,
			   sc->cfg.bus_ovp_disable ? SC8548_VBUSOVP_DIS_MASK : 0);
	sc8548_update_bits(sc, SC8548_REG_IBUSOCP, SC8548_IBUSOCP_DIS_MASK,
			   sc->cfg.bus_ocp_disable ? SC8548_IBUSOCP_DIS_MASK : 0);

	sc8548_set_batovp_th(sc, sc->cfg.bat_ovp_th);
	sc8548_set_batocp_th(sc, sc->cfg.bat_ocp_th);
	sc8548_set_acovp_th(sc, sc->cfg.ac_ovp_th);
	sc8548_set_busovp_th(sc, sc->cfg.bus_ovp_th);
	sc8548_set_busocp_th(sc, sc->cfg.bus_ocp_th);

	if (sc->cfg.sense_r_mohm == 2 || sc->cfg.sense_r_mohm == 5)
		sc8548_update_bits(sc, SC8548_REG_CTRL2, 0x04,
				   (sc->cfg.sense_r_mohm == 2) ? 0x04 : 0x00);

	/* Disable BAT_OCP in REG 0x01 bit 7 */
	sc8548_update_bits(sc, SC8548_REG_IBATOCP, SC8548_IBATOCP_DIS_MASK,
			   SC8548_IBATOCP_DIS_MASK);

	/* ADC configuration (REG 0x11 and REG 0x12) */
	sc8548_update_bits(sc, SC8548_REG_ADCCTRL, SC8548_ADC_EN_MASK, 0);
	sc8548_update_bits(sc, SC8548_REG_ADCEN, 0x02, 0);
	sc8548_update_bits(sc, SC8548_REG_ADCEN, 0x40, 0);
	sc8548_update_bits(sc, SC8548_REG_ADCEN, 0x10, 0);
	sc8548_update_bits(sc, SC8548_REG_ADCEN, 0x08, 0);
	sc8548_update_bits(sc, SC8548_REG_ADCEN, 0x04, 0x04);
	sc8548_update_bits(sc, SC8548_REG_ADCEN, 0x01, 0);
	sc8548_update_bits(sc, SC8548_REG_ADCEN, 0x20, 0);
	sc8548_update_bits(sc, SC8548_REG_ADCCTRL, SC8548_ADC_EN_MASK, 0);

	sc8548_update_bits(sc, SC8548_REG_0B, 0x83, 0x01);
	sc8548_update_bits(sc, SC8548_REG_0C, 0x8F, 0x04);
	sc8548_update_bits(sc, SC8548_REG_CTRL2, 0x10, 0x00);

	if (sc->dev_id == SC8549_DEVICE_ID) {
		sc8548_update_bits(sc, SC8548_REG_0A, 0x03, 0x00);
		sc8548_update_bits(sc, SC8548_REG_VDROPOVP, 0x01, 0x00);
		sc8548_update_bits(sc, SC8548_REG_VDROPOVP, 0x02, 0x02);
		sc8548_update_bits(sc, SC8548_REG_0A, 0x80, 0x00);
		sc8548_update_bits(sc, SC8548_REG_0B, 0x80, 0x00);
		sc8548_update_bits(sc, SC8548_REG_0C, 0x80, 0x00);
	}

	if (sc->is_master) {
		sc8548_update_bits(sc, SC8548_REG_DPDM1, 0x80, 0x80);
		sc8548_update_bits(sc, SC8548_REG_DPDM1, 0x40, 0x40);
		sc8548_update_bits(sc, SC8548_REG_DPDM1, 0x01, 0x01);
	}
	sc8548_update_bits(sc, SC8548_REG_DPDM1, 0x20, 0x00);
	sc8548_update_bits(sc, SC8548_REG_DPDM1, 0x10, 0x00);
	sc8548_update_bits(sc, SC8548_REG_DPDM1, 0x08, 0x00);
	sc8548_update_bits(sc, SC8548_REG_DPDM1, 0x04, 0x00);
	sc8548_update_bits(sc, SC8548_REG_DPDM1, 0x02, 0x00);

	sc8548_update_bits(sc, SC8548_REG_DPDM2, 0x40, 0x00);
	sc8548_update_bits(sc, SC8548_REG_DPDM2, 0x30, 0x00);
	sc8548_update_bits(sc, SC8548_REG_DPDM2, 0x0C, 0x00);
	sc8548_update_bits(sc, SC8548_REG_DPDM2, 0x02, 0x00);
	sc8548_update_bits(sc, SC8548_REG_DPDM2, 0x01, 0x00);

	sc8548_write_byte(sc, SC8548_REG_3A, 0x08);
	if (sc->dev_id == SC8548_DEVICE_ID)
		sc8548_update_bits(sc, SC8548_REG_CTRL1, 0x0F, 0x00);

	return 0;
}

static int sc8548_get_adc_data(struct sc8548_chip *sc, enum sc8548_adc_ch ch, int *result)
{
	u8 reg11 = 0;
	u16 raw = 0;
	u32 val;
	int ret;

	if (ch >= SC8548_ADC_MAX)
		return -EINVAL;

	ret = sc8548_read_byte(sc, SC8548_REG_ADCCTRL, &reg11);
	if (ret == 0 && !(reg11 & SC8548_ADC_EN_MASK)) {
		sc8548_update_bits(sc, SC8548_REG_ADCCTRL, SC8548_ADC_EN_MASK,
				   SC8548_ADC_EN_MASK);
		msleep(20);
	}

	ret = sc8548_read_word_be(sc, SC8548_REG_IBUSADC_H + ((u8)ch << 1), &raw);
	if (ret < 0)
		return ret;

	switch (ch) {
	case SC8548_ADC_IBUS:
		val = ((u32)raw * 1875 / 1000) * 1000;
		break;
	case SC8548_ADC_VBUS:
	case SC8548_ADC_IBAT:
		val = ((u32)raw * 375 / 100) * 1000;
		break;
	case SC8548_ADC_VAC:
		val = ((u32)raw * 5) * 1000;
		break;
	case SC8548_ADC_VOUT:
	case SC8548_ADC_VBAT:
		val = ((u32)raw * 125 / 100) * 1000;
		break;
	case SC8548_ADC_TDIE:
		val = raw >> 1;
		break;
	default:
		val = 0;
		break;
	}
	*result = (int)val;
	return 0;
}

/* Charger Class Ops (exact from 5.10 sc8548_charger.ko) */
static int sc8548_enable_chg(struct charger_device *chg_dev, bool en)
{
	struct sc8548_chip *sc = charger_get_data(chg_dev);

	sc->chg_enabled = en;
	sc8548_update_bits(sc, SC8548_REG_CTRL3, 0x07, en ? 0x05 : 0x00);
	return sc8548_update_bits(sc, SC8548_REG_CTRL1, SC8548_CHG_EN_MASK,
				  en ? SC8548_CHG_EN_MASK : 0);
}

static int sc8548_is_chg_enabled(struct charger_device *chg_dev, bool *en)
{
	struct sc8548_chip *sc = charger_get_data(chg_dev);
	u8 val = 0;
	int ret;

	ret = sc8548_read_byte(sc, SC8548_REG_CTRL1, &val);
	if (ret < 0)
		return ret;
	*en = !!(val & SC8548_CHG_EN_MASK);
	return 0;
}

static int sc8548_map_adc_ch(enum adc_channel chan)
{
	switch (chan) {
	case ADC_CHANNEL_VBUS:
		return SC8548_ADC_VBUS;
	case ADC_CHANNEL_VBAT:
		return SC8548_ADC_VBAT;
	case ADC_CHANNEL_IBUS:
		return SC8548_ADC_IBUS;
	case ADC_CHANNEL_IBAT:
		return SC8548_ADC_IBAT;
	case ADC_CHANNEL_TEMP_JC:
		return SC8548_ADC_TDIE;
	case ADC_CHANNEL_VOUT:
		return SC8548_ADC_VOUT;
	default:
		return -EINVAL;
	}
}

static int sc8548_get_adc(struct charger_device *chg_dev, enum adc_channel chan,
			  int *min, int *max)
{
	struct sc8548_chip *sc = charger_get_data(chg_dev);
	int ch, val = 0, ret;

	if (chan == ADC_CHANNEL_TBAT) {
		*min = 25;
		*max = 25;
		return 0;
	}
	ch = sc8548_map_adc_ch(chan);
	if (ch < 0)
		return ch;
	ret = sc8548_get_adc_data(sc, ch, &val);
	if (ret < 0)
		return ret;
	*min = val;
	*max = val;
	return 0;
}

static int sc8548_get_adc_accuracy(struct charger_device *chg_dev,
				   enum adc_channel chan, int *min, int *max)
{
	int ch = sc8548_map_adc_ch(chan);

	if (ch < 0)
		return ch;
	*min = sc8548_adc_acc[ch];
	*max = sc8548_adc_acc[ch];
	return 0;
}

static int sc8548_set_vbusovp(struct charger_device *chg_dev, u32 uV)
{
	struct sc8548_chip *sc = charger_get_data(chg_dev);

	return sc8548_set_busovp_th(sc, uV / 1000);
}

static int sc8548_set_ibusocp(struct charger_device *chg_dev, u32 uA)
{
	struct sc8548_chip *sc = charger_get_data(chg_dev);

	return sc8548_set_busocp_th(sc, uA / 1000);
}

static int sc8548_set_vbatovp(struct charger_device *chg_dev, u32 uV)
{
	struct sc8548_chip *sc = charger_get_data(chg_dev);

	return sc8548_set_batovp_th(sc, uV / 1000);
}

static int sc8548_set_ibatocp(struct charger_device *chg_dev, u32 uA)
{
	struct sc8548_chip *sc = charger_get_data(chg_dev);

	return sc8548_set_batocp_th(sc, uA / 1000);
}

static int sc8548_set_vbatovp_alarm(struct charger_device *chg_dev, u32 uV)
{
	return 0;
}

static int sc8548_reset_vbatovp_alarm(struct charger_device *chg_dev)
{
	return 0;
}

static int sc8548_set_vbusovp_alarm(struct charger_device *chg_dev, u32 uV)
{
	return 0;
}

static int sc8548_reset_vbusovp_alarm(struct charger_device *chg_dev)
{
	return 0;
}

static int sc8548_init_chip(struct charger_device *chg_dev)
{
	struct sc8548_chip *sc = charger_get_data(chg_dev);
	u8 reg04 = 0;
	int ret;

	sc8548_update_bits(sc, SC8548_REG_ADCCTRL, SC8548_ADC_EN_MASK, SC8548_ADC_EN_MASK);
	ret = sc8548_read_byte(sc, SC8548_REG_VBUSOVP, &reg04);
	if (ret == 0 && reg04 == 0x3A)
		sc8548_init_device(sc);
	return 0;
}

static int sc8548_is_vbuslowerr(struct charger_device *chg_dev, bool *err)
{
	struct sc8548_chip *sc = charger_get_data(chg_dev);
	u8 val = 0;
	int ret;

	ret = sc8548_read_byte(sc, SC8548_REG_06, &val);
	if (ret < 0)
		return ret;
	*err = !!(val & BIT(5));
	return 0;
}

static int __maybe_unused sc8548_is_vbushigherr(struct charger_device *chg_dev, bool *err)
{
	struct sc8548_chip *sc = charger_get_data(chg_dev);
	u8 val = 0;
	int ret;

	ret = sc8548_read_byte(sc, SC8548_REG_06, &val);
	if (ret < 0)
		return ret;
	*err = !!(val & BIT(4));
	return 0;
}

static int sc8548_plug_out(struct charger_device *chg_dev)
{
	struct sc8548_chip *sc = charger_get_data(chg_dev);

	sc->rfc_ready = false;
	sc8548_write_byte(sc, SC8548_REG_DPDM1, 0x00);
	sc8548_write_byte(sc, SC8548_REG_DPDM2, 0x00);
	sc8548_write_byte(sc, SC8548_REG_3D, 0x00);
	return sc8548_update_bits(sc, SC8548_REG_ADCCTRL, SC8548_ADC_EN_MASK, 0);
}

/*
 * RFC (Transsion/Richtek fast-charge protocol) over D+/D-.
 *
 * The RS4 routes D+/D- to the SC8548, which detects the adapter itself (the stock device tree's "switch_built_in_ic") and
 * can then bridge the I2C bus it sits on to D+/D-, where the adapter answers as an I2C device (rfc_ta, 0x1b). Register
 * values and delays are the stock 5.10 driver's (sc8548_rfc_detect / sc8548_i2c_trans / sc8548_rfc_reset), for both
 * device ids.
 */
#define SC8548_DPDM_DP(v)		((v) & 0x07)
#define SC8548_DPDM_DM(v)		(((v) >> 3) & 0x07)

static struct sc8548_chip *sc8548_rfc_chip(struct charger_device *chg_dev)
{
	if (IS_ERR_OR_NULL(chg_dev) || chg_dev->ops != &sc8548_chg_ops)
		return NULL;
	return charger_get_data(chg_dev);
}

int sc8548_rfc_reset(struct charger_device *chg_dev)
{
	struct sc8548_chip *sc = sc8548_rfc_chip(chg_dev);
	int ret;

	if (!sc)
		return -ENODEV;
	sc->rfc_ready = false;
	sc8548_write_byte(sc, SC8548_REG_DPDM1, 0x00);
	sc8548_write_byte(sc, SC8548_REG_DPDM2, 0x00);
	ret = sc8548_write_byte(sc, SC8548_REG_3D, 0x00);
	if (sc->is_master)
		sc8548_update_bits(sc, SC8548_REG_DPDM1, 0xC1, 0xC1);
	return ret < 0 ? ret : 0;
}
EXPORT_SYMBOL_GPL(sc8548_rfc_reset);

/* 0 = an RFC adapter answered the D+/D- handshake, -ENXIO = another adapter */
int sc8548_rfc_detect(struct charger_device *chg_dev)
{
	struct sc8548_chip *sc = sc8548_rfc_chip(chg_dev);
	u8 both = 0, dp_low = 0;
	bool is_8548;
	int ret;

	if (!sc)
		return -ENODEV;
	is_8548 = sc->dev_id == SC8548_DEVICE_ID;

	/* drive both lines to 3.3 V: both must read back high */
	ret = sc8548_write_byte(sc, SC8548_REG_DPDM1, 0x01);
	if (ret < 0)
		return ret;
	sc8548_write_byte(sc, SC8548_REG_DPDM2, 0x3F);
	msleep(20);
	ret = sc8548_read_byte(sc, SC8548_REG_DPDM3, &both);
	if (ret < 0)
		goto fail;
	if (is_8548 ? (SC8548_DPDM_DP(both) != 6 || SC8548_DPDM_DM(both) != 6) :
		      (SC8548_DPDM_DP(both) != 5 || SC8548_DPDM_DM(both) != 5)) {
		ret = -ENXIO;
		goto fail;
	}

	/* pull D+ down: a DCP shorts the lines (D- follows), an RFC adapter keeps D- high */
	if (is_8548)
		sc8548_write_byte(sc, SC8548_REG_DPDM1, 0x11);
	sc8548_write_byte(sc, SC8548_REG_DPDM2, is_8548 ? 0x32 : 0x33);
	msleep(20);
	ret = sc8548_read_byte(sc, SC8548_REG_DPDM3, &dp_low);
	if (ret < 0)
		goto fail;
	if (is_8548 ? (SC8548_DPDM_DP(dp_low) != 0 || SC8548_DPDM_DM(dp_low) != 6) :
		      (SC8548_DPDM_DP(dp_low) != 1 || SC8548_DPDM_DM(dp_low) != 5)) {
		ret = -ENXIO;
		goto fail;
	}

	sc8548_write_byte(sc, SC8548_REG_DPDM1, 0x01);
	sc8548_write_byte(sc, SC8548_REG_DPDM2, 0x3F);
	sc8548_write_byte(sc, SC8548_REG_3D, 0x10);
	sc->rfc_ready = true;
	dev_info(sc->dev, "rfc: adapter on D+/D- (0x%02x 0x%02x)\n", both, dp_low);
	return 0;
fail:
	dev_info(sc->dev, "rfc: no adapter (0x%02x 0x%02x ret %d)\n", both, dp_low, ret);
	sc8548_rfc_reset(chg_dev);
	return ret;
}
EXPORT_SYMBOL_GPL(sc8548_rfc_detect);

/*
 * Bridge the I2C bus to D+/D- and back. While bridged, i2c_rw_lock stays held: nothing else may talk to the SC8548, and
 * the caller must end with sc8548_rfc_bridge_end() from the same task.
 */
int sc8548_rfc_bridge_begin(struct charger_device *chg_dev)
{
	struct sc8548_chip *sc = sc8548_rfc_chip(chg_dev);
	int ret;

	if (!sc)
		return -ENODEV;
	if (!sc->rfc_ready)
		return -ENOTCONN;
	ret = sc8548_write_byte(sc, SC8548_REG_DPDM2, 0x17);
	if (ret < 0)
		return ret;
	if (sc->dev_id == SC8548_DEVICE_ID) {
		usleep_range(20000, 25000);
		ret = sc8548_write_byte(sc, SC8548_REG_3D, 0xC1);
	} else {
		ret = sc8548_write_byte(sc, SC8548_REG_3D, 0x30);
	}
	if (ret < 0) {
		sc8548_write_byte(sc, SC8548_REG_DPDM2, 0x3F);
		return ret;
	}
	mutex_lock(&sc->i2c_rw_lock);
	udelay(100);
	return 0;
}
EXPORT_SYMBOL_GPL(sc8548_rfc_bridge_begin);

void sc8548_rfc_bridge_end(struct charger_device *chg_dev)
{
	struct sc8548_chip *sc = sc8548_rfc_chip(chg_dev);

	if (!sc)
		return;
	mutex_unlock(&sc->i2c_rw_lock);
	sc8548_write_byte(sc, SC8548_REG_3D, sc->dev_id == SC8548_DEVICE_ID ? 0x40 : 0x10);
	sc8548_write_byte(sc, SC8548_REG_DPDM2, 0x3F);
	udelay(100);
}
EXPORT_SYMBOL_GPL(sc8548_rfc_bridge_end);

static int sc8548_enable_otg(struct charger_device *chg_dev, bool en)
{
	struct sc8548_chip *sc = charger_get_data(chg_dev);

	if (sc->dev_id == SC8548_DEVICE_ID)
		return sc8548_write_byte(sc, SC8548_REG_3B, en ? 0x04 : 0x00);
	return 0;
}

static int __maybe_unused sc8548_adc_init(struct charger_device *chg_dev, bool en)
{
	struct sc8548_chip *sc = charger_get_data(chg_dev);

	if (en)
		sc8548_update_bits(sc, SC8548_REG_CTRL3, 0x07, 0x05);
	return sc8548_update_bits(sc, SC8548_REG_ADCCTRL, SC8548_ADC_EN_MASK,
				  en ? SC8548_ADC_EN_MASK : 0);
}

static int __maybe_unused sc8548_set_ibusucp(struct charger_device *chg_dev, bool en)
{
	struct sc8548_chip *sc = charger_get_data(chg_dev);
	u8 dummy = 0;

	sc8548_update_bits(sc, SC8548_REG_IBUSOCP, SC8548_IBUSOCP_UCP_DIS_MASK,
			   en ? 0 : SC8548_IBUSOCP_UCP_DIS_MASK);
	if (en) {
		if (sc->dev_id == SC8548_DEVICE_ID)
			sc8548_update_bits(sc, SC8548_REG_IBUSOCP, 0x30, 0x20);
		else if (sc->dev_id == SC8549_DEVICE_ID)
			sc8548_update_bits(sc, SC8548_REG_IBUSOCP, 0x20, 0x20);
	}
	sc8548_read_byte(sc, SC8548_REG_IBUSOCP, &dummy);
	return 0;
}

static const struct charger_ops sc8548_chg_ops = {
	.plug_out = sc8548_plug_out,
	.enable = sc8548_enable_chg,
	.is_enabled = sc8548_is_chg_enabled,
	.get_adc = sc8548_get_adc,
	.get_adc_accuracy = sc8548_get_adc_accuracy,
	.set_vbusovp = sc8548_set_vbusovp,
	.set_ibusocp = sc8548_set_ibusocp,
	.set_vbatovp = sc8548_set_vbatovp,
	.set_ibatocp = sc8548_set_ibatocp,
	.set_vbatovp_alarm = sc8548_set_vbatovp_alarm,
	.reset_vbatovp_alarm = sc8548_reset_vbatovp_alarm,
	.set_vbusovp_alarm = sc8548_set_vbusovp_alarm,
	.reset_vbusovp_alarm = sc8548_reset_vbusovp_alarm,
	.init_chip = sc8548_init_chip,
	.is_vbuslowerr = sc8548_is_vbuslowerr,
	.enable_otg = sc8548_enable_otg,
};

/* Power Supply */
static enum power_supply_property sc8548_psy_props[] = {
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_ONLINE,
};

static int sc8548_psy_get_prop(struct power_supply *psy,
			       enum power_supply_property psp,
			       union power_supply_propval *val)
{
	struct sc8548_chip *sc = power_supply_get_drvdata(psy);

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = sc->chg_enabled;
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
		val->intval = 0;
		return 0;
	default:
		return -EINVAL;
	}
}

static int sc8548_psy_set_prop(struct power_supply *psy,
			       enum power_supply_property psp,
			       const union power_supply_propval *val)
{
	struct sc8548_chip *sc = power_supply_get_drvdata(psy);

	if (psp == POWER_SUPPLY_PROP_ONLINE) {
		sc->chg_enabled = !!val->intval;
		if (val->intval)
			sc8548_init_device(sc);
		return 0;
	}
	return -EINVAL;
}

static int sc8548_psy_is_writeable(struct power_supply *psy,
				   enum power_supply_property psp)
{
	return 0;
}

static irqreturn_t sc8548_irq_handler(int irq, void *data)
{
	struct sc8548_chip *sc = data;
	u8 flt_stat = 0, flt_flag = 0;

	sc8548_read_byte(sc, SC8548_REG_FLTSTAT, &flt_stat);
	sc8548_read_byte(sc, SC8548_REG_FLTFLAG, &flt_flag);
	if (flt_flag)
		dev_info(sc->dev, "IRQ flt_stat=0x%02x flt_flag=0x%02x\n",
			 flt_stat, flt_flag);
	return IRQ_HANDLED;
}

static int sc8548_parse_dt(struct sc8548_chip *sc, struct device *dev)
{
	struct device_node *np = dev->of_node;

	if (!np)
		return -ENODEV;

	if (of_property_read_string(np, "chg_name", &sc->chg_name) < 0)
		sc->chg_name = "primary_dvchg";

	sc->is_master = of_property_read_bool(np, "is_master");
	sc->cfg.bat_ovp_disable = of_property_read_bool(np, "sc,sc8548,bat-ovp-disable");
	sc->cfg.bus_ovp_disable = of_property_read_bool(np, "sc,sc8548,bus-ovp-disable");
	sc->cfg.bus_ocp_disable = of_property_read_bool(np, "sc,sc8548,bus-ocp-disable");

	if (of_property_read_u32(np, "sc,sc8548,bat-ovp-threshold", &sc->cfg.bat_ovp_th) < 0)
		sc->cfg.bat_ovp_th = 4550;
	if (of_property_read_u32(np, "sc,sc8548,bat-ocp-threshold", &sc->cfg.bat_ocp_th) < 0)
		sc->cfg.bat_ocp_th = 8000;
	if (of_property_read_u32(np, "sc,sc8548,ac-ovp-threshold", &sc->cfg.ac_ovp_th) < 0)
		sc->cfg.ac_ovp_th = 12000;
	if (of_property_read_u32(np, "sc,sc8548,bus-ovp-threshold", &sc->cfg.bus_ovp_th) < 0)
		sc->cfg.bus_ovp_th = 11000;
	if (of_property_read_u32(np, "sc,sc8548,bus-ocp-threshold", &sc->cfg.bus_ocp_th) < 0)
		sc->cfg.bus_ocp_th = 4500;
	if (of_property_read_u32(np, "sc,sc8548,sense-resistor-mohm", &sc->cfg.sense_r_mohm) < 0)
		sc->cfg.sense_r_mohm = 5;

	sc->irq_gpio = of_get_named_gpio(np, "sc8548,intr", 0);
	return 0;
}

static void sc8548_dump_regs(struct sc8548_chip *sc, const char *tag)
{
	char line[256];
	int pos = 0;
	u8 reg, val;

	for (reg = 0; reg <= 0x3D; reg++) {
		val = 0;
		if (sc8548_read_byte(sc, reg, &val) == 0)
			pos += scnprintf(line + pos, sizeof(line) - pos,
					 "%02x:%02x ", reg, val);
		if (((reg + 1) % 16 == 0) || reg == 0x3D) {
			dev_info(sc->dev, "regs[%s] %s\n", tag, line);
			pos = 0;
		}
	}
}

static ssize_t registers_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct sc8548_chip *sc = dev_get_drvdata(dev);
	int len = 0;
	u8 reg, val;

	for (reg = 0; reg <= 0x3D; reg++) {
		val = 0;
		if (sc8548_read_byte(sc, reg, &val) == 0)
			len += scnprintf(buf + len, PAGE_SIZE - len,
					 "Reg[0x%02x] = 0x%02x\n", reg, val);
	}
	return len;
}

static ssize_t registers_store(struct device *dev,
			       struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct sc8548_chip *sc = dev_get_drvdata(dev);
	unsigned int reg = 0, val = 0;

	if (sscanf(buf, "%x %x", &reg, &val) == 2 && reg <= 0x3D) {
		sc8548_write_byte(sc, (u8)reg, (u8)val);
		dev_info(sc->dev, "sysfs write Reg[0x%02x] = 0x%02x\n", reg, val);
	}
	return count;
}

static DEVICE_ATTR_RW(registers);

static int sc8548_charger_probe(struct i2c_client *client)
{
	struct sc8548_chip *sc;
	struct power_supply_config psy_cfg = {};
	u8 dev_id = 0;
	int ret;

	sc = devm_kzalloc(&client->dev, sizeof(*sc), GFP_KERNEL);
	if (!sc)
		return -ENOMEM;

	sc->dev = &client->dev;
	sc->client = client;
	i2c_set_clientdata(client, sc);
	mutex_init(&sc->i2c_rw_lock);
	mutex_init(&sc->irq_complete);

	ret = sc8548_read_byte(sc, SC8548_REG_DEVICE_ID, &dev_id);
	if (ret < 0) {
		usleep_range(50000, 55000);
		ret = sc8548_read_byte(sc, SC8548_REG_DEVICE_ID, &dev_id);
	}
	if (ret < 0 || (dev_id != SC8548_DEVICE_ID && dev_id != SC8549_DEVICE_ID)) {
		dev_err(sc->dev, "failed to detect SC8548 (id=0x%02x, ret=%d)\n", dev_id, ret);
		return -ENODEV;
	}
	sc->dev_id = dev_id;
	dev_info(sc->dev, "detected SouthChip SC8548/SC8549 (id=0x%02x)\n", dev_id);

	sc8548_dump_regs(sc, "before_init");
	sc8548_parse_dt(sc, &client->dev);
	sc8548_init_device(sc);
	sc8548_dump_regs(sc, "after_init");
	ret = sysfs_create_file(&sc->dev->kobj, &dev_attr_registers.attr);
	if (ret < 0)
		dev_warn(sc->dev, "sysfs_create_file failed: %d\n", ret);

	/* Register power_supply */
	sc->psy_desc.name = sc->chg_name;
	sc->psy_desc.type = POWER_SUPPLY_TYPE_MAINS;
	sc->psy_desc.properties = sc8548_psy_props;
	sc->psy_desc.num_properties = ARRAY_SIZE(sc8548_psy_props);
	sc->psy_desc.get_property = sc8548_psy_get_prop;
	sc->psy_desc.set_property = sc8548_psy_set_prop;
	sc->psy_desc.property_is_writeable = sc8548_psy_is_writeable;
	psy_cfg.drv_data = sc;
	psy_cfg.of_node = client->dev.of_node;
	sc->psy = devm_power_supply_register(sc->dev, &sc->psy_desc, &psy_cfg);
	if (IS_ERR(sc->psy))
		dev_warn(sc->dev, "failed to register power_supply: %ld\n", PTR_ERR(sc->psy));

	/* Register charger_device ("primary_dvchg") */
	sc->chg_props.alias_name = sc->chg_name;
	sc->chg_dev = charger_device_register(sc->chg_name, sc->dev, sc,
					      &sc8548_chg_ops, &sc->chg_props);
	if (IS_ERR_OR_NULL(sc->chg_dev)) {
		ret = IS_ERR(sc->chg_dev) ? PTR_ERR(sc->chg_dev) : -EINVAL;
		dev_err(sc->dev, "failed to register charger_device %s: %d\n",
			sc->chg_name, ret);
		return ret;
	}

	if (gpio_is_valid(sc->irq_gpio)) {
		sc->irq = gpio_to_irq(sc->irq_gpio);
		if (sc->irq > 0) {
			ret = devm_request_threaded_irq(sc->dev, sc->irq, NULL,
							sc8548_irq_handler,
							IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
							"sc8548 charger irq", sc);
			if (ret == 0)
				irq_set_irq_wake(sc->irq, 1);
			else
				dev_warn(sc->dev, "request irq %d failed: %d\n", sc->irq, ret);
		}
	}

	device_init_wakeup(sc->dev, true);
	if (sc->irq > 0)
		sc8548_irq_handler(sc->irq, sc);

	/* Post-IRQ probe registers (0x0e04..0x0e40 in 5.10 sc8548_charger_probe) */
	sc8548_update_bits(sc, SC8548_REG_0D, 0xC0, 0xC0);
	if (sc->dev_id == SC8548_DEVICE_ID || sc->dev_id == SC8549_DEVICE_ID)
		sc8548_update_bits(sc, SC8548_REG_0D, 0x30, 0x30);

	dev_info(sc->dev, "sc8548 probe success (%s)\n", sc->chg_name);
	return 0;
}

static void sc8548_charger_remove(struct i2c_client *client)
{
	struct sc8548_chip *sc = i2c_get_clientdata(client);

	sysfs_remove_file(&client->dev.kobj, &dev_attr_registers.attr);
	if (sc && !IS_ERR_OR_NULL(sc->chg_dev))
		charger_device_unregister(sc->chg_dev);
}

static void sc8548_charger_shutdown(struct i2c_client *client)
{
	struct sc8548_chip *sc = i2c_get_clientdata(client);

	if (!sc)
		return;
	sc8548_update_bits(sc, SC8548_REG_ADCCTRL, SC8548_ADC_EN_MASK, 0);
	if (sc->irq > 0)
		disable_irq_nosync(sc->irq);
	sc8548_write_byte(sc, SC8548_REG_DPDM1, 0x00);
	sc8548_write_byte(sc, SC8548_REG_DPDM2, 0x00);
	sc8548_write_byte(sc, SC8548_REG_3D, 0x00);
}

static const struct of_device_id sc8548_of_match[] = {
	{ .compatible = "sc,sc8548-standalone" },
	{ .compatible = "southchip,sc8548-standalone" },
	{ },
};
MODULE_DEVICE_TABLE(of, sc8548_of_match);

static const struct i2c_device_id sc8548_i2c_id[] = {
	{ "sc8548-standalone", 0 },
	{ },
};
MODULE_DEVICE_TABLE(i2c, sc8548_i2c_id);

static struct i2c_driver sc8548_charger_driver = {
	.driver = {
		.name = "sc8548-charger",
		.owner = THIS_MODULE,
		.of_match_table = sc8548_of_match,
	},
	.probe = sc8548_charger_probe,
	.remove = sc8548_charger_remove,
	.shutdown = sc8548_charger_shutdown,
	.id_table = sc8548_i2c_id,
};
module_i2c_driver(sc8548_charger_driver);

MODULE_DESCRIPTION("SouthChip SC8548 2:1 Divider Charger Driver");
MODULE_LICENSE("GPL");
