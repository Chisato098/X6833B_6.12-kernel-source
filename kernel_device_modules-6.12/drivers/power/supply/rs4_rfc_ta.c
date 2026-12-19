// SPDX-License-Identifier: GPL-2.0
/*
 * RFC fast-charge adapter (the itel RS4's 45 W brick) for MediaTek's 6.12 charger stack.
 *
 * "RFC" is the adapter protocol Transsion ships with Richtek adapters. The brick is a DCP that also answers as an I2C
 * device (0x1b) on D+/D-; on the RS4 the SC8548 charge pump detects it and bridges its own I2C bus to D+/D-
 * (sc8548_rfc.h). The stock 5.10 kernel split this over four modules (usb_switch, rfc_ta, prop_ta_class, pca_rfc_ta)
 * without source; this driver is written from their observed register protocol and does the same three jobs:
 *
 *   1. after BC1.2 says DCP, run the D+/D- handshake and remember whether an RFC adapter is there;
 *   2. talk to it: [reg, crc8] -> [data, crc8] for reads, [reg, len, data, crc8] for writes (CRC-8, polynomial 7);
 *   3. offer it to the PE5.0 algorithm as the adapter device "rfc_adapter" (the stock device tree's support_ta entry).
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>

#include "adapter_class.h"
#include "charger_class.h"
#include "sc8548_rfc.h"

#define RFC_REG_VERINFO		0xA0	/* 4 */
#define RFC_REG_FWCODE		0xA1	/* 4 */
#define RFC_REG_MFINFO		0xA2	/* 8, ASCII */
#define RFC_REG_PWR_LIMIT	0xA4	/* 2, 0.1 W */
#define RFC_REG_MAX_CAP		0xA5	/* 4, mV | mA << 16 */
#define RFC_REG_MIN_CAP		0xA6	/* 4, mV | mA << 16 */
#define RFC_REG_OUTPUT		0xA7	/* 4, mV | mA << 16 */
#define RFC_REG_STATUS		0xA8	/* 4 */
#define RFC_REG_TEMP		0xA9	/* 2, low byte = deg C */
#define RFC_REG_MODE		0xB1	/* 1 */
#define RFC_REG_SET_CAP		0xB2	/* 4, mV | mA << 16 */
#define RFC_REG_WDT		0xB3	/* 2 */

#define RFC_STATUS_CC		BIT(0)
#define RFC_STATUS_OVP		BIT(16)
#define RFC_STATUS_OTP		(BIT(17) | BIT(18))
#define RFC_STATUS_OCP		BIT(20)
#define RFC_MODE_WDT_EN		BIT(1)

#define RFC_MAX_DATA		8
#define RFC_RETRY		5
#define RFC_DETECT_RETRY	4

/* safe output when fast charging ends: what a plain 5 V adapter gives */
#define RFC_SAFE_MV		5300
#define RFC_SAFE_MA		3000

struct rfc_ta {
	struct device *dev;
	struct i2c_client *client;
	struct mutex io_lock;
	struct adapter_device *adapter;
	struct charger_device *dvchg;
	struct power_supply *chg_psy;
	struct notifier_block psy_nb;
	struct work_struct detect_work;
	struct wakeup_source *ws;
	bool plugged;		/* a DCP is plugged in and was checked */
	bool attached;		/* ... and it is an RFC adapter */
	u32 vta_step;
	u32 ita_step;
	u32 ita_gap_per_vstep;
	bool pwr_lmt;
	bool support_meas_cap;
	bool support_status;
	bool support_cc;
};

/* CRC-8, polynomial x^8 + x^2 + x + 1, MSB first, init 0 */
static u8 rfc_crc8(const u8 *data, int len)
{
	u8 crc = 0;
	int bit;

	while (len--) {
		crc ^= *data++;
		for (bit = 0; bit < 8; bit++)
			crc = crc & 0x80 ? crc << 1 ^ 0x07 : crc << 1;
	}
	return crc;
}

static struct charger_device *rfc_dvchg(struct rfc_ta *rt)
{
	if (!rt->dvchg)
		rt->dvchg = get_charger_by_name("primary_dvchg");
	return rt->dvchg;
}

static int rfc_xfer_read(struct rfc_ta *rt, u8 reg, u8 *data, u8 len)
{
	u8 cmd[2] = { reg }, buf[RFC_MAX_DATA + 1] = { 0 };
	int ret;

	cmd[1] = rfc_crc8(cmd, 1);
	ret = i2c_master_send(rt->client, cmd, sizeof(cmd));
	if (ret < 0)
		return ret;
	usleep_range(1000, 1100);
	ret = i2c_master_recv(rt->client, buf, len + 1);
	if (ret < 0)
		return ret;
	if (ret != len + 1 || rfc_crc8(buf, len) != buf[len])
		return -EBADMSG;
	memcpy(data, buf, len);
	return 0;
}

static int rfc_xfer_write(struct rfc_ta *rt, u8 reg, const u8 *data, u8 len)
{
	u8 buf[RFC_MAX_DATA + 3] = { reg, len };
	int ret;

	memcpy(buf + 2, data, len);
	buf[len + 2] = rfc_crc8(buf, len + 2);
	ret = i2c_master_send(rt->client, buf, len + 3);
	return ret < 0 ? ret : 0;
}

static int rfc_io(struct rfc_ta *rt, u8 reg, u8 *data, u8 len, bool write)
{
	struct charger_device *dvchg = rfc_dvchg(rt);
	int ret = -ENODEV, i;

	if (!dvchg || len > RFC_MAX_DATA)
		return -ENODEV;

	mutex_lock(&rt->io_lock);
	for (i = 0; i < RFC_RETRY; i++) {
		if (!READ_ONCE(rt->attached)) {
			ret = -ENOTCONN;
			break;
		}
		ret = sc8548_rfc_bridge_begin(dvchg);
		if (ret < 0)
			break;
		ret = write ? rfc_xfer_write(rt, reg, data, len) : rfc_xfer_read(rt, reg, data, len);
		sc8548_rfc_bridge_end(dvchg);
		if (!ret)
			break;
		udelay(20);
	}
	usleep_range(1000, 1100);
	mutex_unlock(&rt->io_lock);
	if (ret < 0)
		dev_err_ratelimited(rt->dev, "%s 0x%02x failed: %d\n", write ? "write" : "read", reg, ret);
	return ret;
}

static int rfc_read32(struct rfc_ta *rt, u8 reg, u32 *val)
{
	u8 b[4];
	int ret = rfc_io(rt, reg, b, sizeof(b), false);

	if (!ret)
		*val = get_unaligned_le32(b);
	return ret;
}

/* write, then read back: the adapter drops a command it did not like without a NAK */
static int rfc_write_verify(struct rfc_ta *rt, u8 reg, const u8 *data, u8 len)
{
	u8 tmp[RFC_MAX_DATA], back[RFC_MAX_DATA];
	int ret = -EIO, i;

	for (i = 0; i < RFC_RETRY; i++) {
		memcpy(tmp, data, len);
		ret = rfc_io(rt, reg, tmp, len, true);
		if (ret < 0)
			continue;
		ret = rfc_io(rt, reg, back, len, false);
		if (ret < 0)
			continue;
		if (!memcmp(back, data, len))
			return 0;
		ret = -EIO;
	}
	return ret;
}

static int rfc_set_output(struct rfc_ta *rt, int mV, int mA)
{
	u8 b[4];
	int ret;

	if (mV < 0 || mV > U16_MAX || mA < 0 || mA > U16_MAX)
		return -EINVAL;
	put_unaligned_le32((u32)mV | (u32)mA << 16, b);
	ret = rfc_write_verify(rt, RFC_REG_SET_CAP, b, sizeof(b));
	dev_dbg(rt->dev, "set %d mV %d mA: %d\n", mV, mA, ret);
	return ret;
}

/* ---- adapter_class ---- */

static int rfc_adapter_get_property(struct adapter_device *adap, enum adapter_property prop)
{
	struct rfc_ta *rt = adapter_dev_get_drvdata(adap);

	if (prop == CAP_TYPE)
		return READ_ONCE(rt->attached) ? MTK_PD_APDO : MTK_CAP_TYPE_UNKNOWN;
	return 0;
}

static int rfc_adapter_get_status(struct adapter_device *adap, struct adapter_status *sta)
{
	struct rfc_ta *rt = adapter_dev_get_drvdata(adap);
	u8 temp[2];
	u32 val;
	int ret;

	ret = rfc_read32(rt, RFC_REG_STATUS, &val);
	if (ret < 0)
		return ret;
	ret = rfc_io(rt, RFC_REG_TEMP, temp, sizeof(temp), false);
	if (ret < 0)
		return ret;
	sta->temperature = temp[0];
	sta->ocp = !!(val & RFC_STATUS_OCP);
	sta->otp = !!(val & RFC_STATUS_OTP);
	sta->ovp = !!(val & RFC_STATUS_OVP);
	return MTK_ADAPTER_OK;
}

static int rfc_adapter_set_cap(struct adapter_device *adap, enum adapter_cap_type type, int mV, int mA)
{
	return rfc_set_output(adapter_dev_get_drvdata(adap), mV, mA);
}

static int rfc_adapter_get_output(struct adapter_device *adap, int *mV, int *mA)
{
	u32 val;
	int ret = rfc_read32(adapter_dev_get_drvdata(adap), RFC_REG_OUTPUT, &val);

	if (ret < 0)
		return ret;
	*mV = val & 0xFFFF;
	*mA = val >> 16;
	return MTK_ADAPTER_OK;
}

static int rfc_adapter_authentication(struct adapter_device *adap, struct adapter_auth_data *data)
{
	struct rfc_ta *rt = adapter_dev_get_drvdata(adap);
	u32 min_cap, max_cap;
	u8 mf[8], pwr[2];
	int ret, watt;

	if (!READ_ONCE(rt->attached))
		return -ENOTCONN;

	ret = rfc_io(rt, RFC_REG_MFINFO, mf, sizeof(mf), false);
	if (ret < 0)
		return ret;
	if (!memcmp(mf, "ABCDIP33", sizeof(mf))) {
		/* these bricks must be told to leave 5 V before they report their range */
		ret = rfc_set_output(rt, 5500, 2200);
		if (ret < 0)
			return ret;
	}
	ret = rfc_read32(rt, RFC_REG_MIN_CAP, &min_cap);
	if (ret < 0)
		return ret;
	ret = rfc_read32(rt, RFC_REG_MAX_CAP, &max_cap);
	if (ret < 0)
		return ret;
	ret = rfc_io(rt, RFC_REG_PWR_LIMIT, pwr, sizeof(pwr), false);
	if (ret < 0)
		return ret;
	watt = get_unaligned_le16(pwr) / 10;

	dev_info(rt->dev, "adapter %.8s: %u-%u mV, %u mA, %d W\n", mf, min_cap & 0xFFFF, max_cap & 0xFFFF,
		 max_cap >> 16, watt);

	if ((min_cap & 0xFFFF) > data->vcap_min || (max_cap & 0xFFFF) < data->vcap_max ||
	    (max_cap >> 16) < data->icap_min) {
		dev_info(rt->dev, "range does not cover %d-%d mV %d mA\n", data->vcap_min, data->vcap_max,
			 data->icap_min);
		return -EINVAL;
	}

	data->vta_min = min_cap & 0xFFFF;
	data->vta_max = max_cap & 0xFFFF;
	data->ita_max = max_cap >> 16;
	data->pdp = watt;
	data->pwr_lmt = rt->pwr_lmt;
	data->support_cc = rt->support_cc;
	data->support_meas_cap = rt->support_meas_cap;
	data->support_status = rt->support_status;
	data->vta_step = rt->vta_step << (watt < 34);
	data->ita_step = rt->ita_step;
	data->ita_gap_per_vstep = rt->ita_gap_per_vstep;
	return MTK_ADAPTER_OK;
}

static int rfc_adapter_is_cc(struct adapter_device *adap, bool *cc)
{
	u32 val;
	int ret = rfc_read32(adapter_dev_get_drvdata(adap), RFC_REG_STATUS, &val);

	if (ret < 0)
		return ret;
	*cc = !!(val & RFC_STATUS_CC);
	return MTK_ADAPTER_OK;
}

static int rfc_adapter_set_wdt(struct adapter_device *adap, u32 ms)
{
	u8 b[2];

	put_unaligned_le16(min_t(u32, ms, U16_MAX), b);
	return rfc_write_verify(adapter_dev_get_drvdata(adap), RFC_REG_WDT, b, sizeof(b));
}

static int rfc_adapter_enable_wdt(struct adapter_device *adap, bool en)
{
	struct rfc_ta *rt = adapter_dev_get_drvdata(adap);
	u8 mode;
	int ret;

	ret = rfc_io(rt, RFC_REG_MODE, &mode, 1, false);
	if (ret < 0)
		return ret;
	mode = en ? mode | RFC_MODE_WDT_EN : mode & ~RFC_MODE_WDT_EN;
	return rfc_write_verify(rt, RFC_REG_MODE, &mode, 1);
}

static int rfc_adapter_send_hardreset(struct adapter_device *adap)
{
	rfc_adapter_enable_wdt(adap, false);
	return rfc_set_output(adapter_dev_get_drvdata(adap), RFC_SAFE_MV, RFC_SAFE_MA);
}

static const struct adapter_ops rfc_adapter_ops = {
	.get_property = rfc_adapter_get_property,
	.get_status = rfc_adapter_get_status,
	.set_cap = rfc_adapter_set_cap,
	.get_output = rfc_adapter_get_output,
	.authentication = rfc_adapter_authentication,
	.is_cc = rfc_adapter_is_cc,
	.set_wdt = rfc_adapter_set_wdt,
	.enable_wdt = rfc_adapter_enable_wdt,
	.send_hardreset = rfc_adapter_send_hardreset,
};

/* ---- plug detection ---- */

static int rfc_psy_get(struct power_supply *psy, enum power_supply_property psp)
{
	union power_supply_propval val = { 0 };

	return power_supply_get_property(psy, psp, &val) < 0 ? 0 : val.intval;
}

/* A PD contract owns the port: never drive D+/D- under it */
static bool rfc_pd_active(void)
{
	struct adapter_device *pd = get_adapter_by_name("pd_adapter");
	int type;

	if (!pd)
		return false;
	type = adapter_dev_get_property(pd, CAP_TYPE);
	return type == MTK_PD || type == MTK_PD_APDO;
}

static void rfc_detect_work(struct work_struct *work)
{
	struct rfc_ta *rt = container_of(work, struct rfc_ta, detect_work);
	struct charger_device *dvchg = rfc_dvchg(rt);
	bool dcp;
	u32 val;
	int i, ret = -ENXIO;

	if (!rt->chg_psy || !dvchg)
		return;

	dcp = rfc_psy_get(rt->chg_psy, POWER_SUPPLY_PROP_ONLINE) &&
	      rfc_psy_get(rt->chg_psy, POWER_SUPPLY_PROP_TYPE) == POWER_SUPPLY_TYPE_USB_DCP;

	if (!dcp) {
		if (rt->plugged) {
			rt->plugged = false;
			/* wait for a transfer in flight: it holds the SC8548's bus lock */
			WRITE_ONCE(rt->attached, false);
			mutex_lock(&rt->io_lock);
			sc8548_rfc_reset(dvchg);
			mutex_unlock(&rt->io_lock);
			dev_info(rt->dev, "unplugged\n");
		}
		return;
	}
	if (rt->plugged)
		return;
	rt->plugged = true;
	if (rfc_pd_active())
		return;

	__pm_stay_awake(rt->ws);
	for (i = 0; i < RFC_DETECT_RETRY && ret == -ENXIO; i++)
		ret = sc8548_rfc_detect(dvchg);
	if (!ret) {
		WRITE_ONCE(rt->attached, true);
		/* the handshake alone is not proof: the adapter must answer with a valid CRC */
		ret = rfc_read32(rt, RFC_REG_MIN_CAP, &val);
		if (ret < 0) {
			WRITE_ONCE(rt->attached, false);
			sc8548_rfc_reset(dvchg);
		}
	}
	dev_info(rt->dev, "DCP: %s\n", rt->attached ? "RFC adapter" : "plain adapter");
	__pm_relax(rt->ws);
	if (rt->attached)
		power_supply_changed(rt->chg_psy);	/* run the charging algorithm again, now with this adapter */
}

static int rfc_psy_notifier(struct notifier_block *nb, unsigned long event, void *data)
{
	struct rfc_ta *rt = container_of(nb, struct rfc_ta, psy_nb);
	struct power_supply *psy = data;

	if (event != PSY_EVENT_PROP_CHANGED)
		return NOTIFY_DONE;
	if (!rt->chg_psy && !strcmp(psy->desc->name, "primary_chg"))
		rt->chg_psy = power_supply_get_by_name("primary_chg");
	if (psy == rt->chg_psy)
		schedule_work(&rt->detect_work);
	return NOTIFY_OK;
}

static void rfc_parse_dt(struct rfc_ta *rt)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "richtek,pca_rfc_ta");

	rt->vta_step = 20;
	rt->ita_step = 30;
	rt->ita_gap_per_vstep = 20;
	if (!np)
		return;
	of_property_read_u32(np, "vta_step", &rt->vta_step);
	of_property_read_u32(np, "ita_step", &rt->ita_step);
	of_property_read_u32(np, "ita_gap_per_vstep", &rt->ita_gap_per_vstep);
	rt->pwr_lmt = of_property_read_bool(np, "pwr_lmt");
	rt->support_meas_cap = of_property_read_bool(np, "support_meas_cap");
	rt->support_status = of_property_read_bool(np, "support_status");
	rt->support_cc = of_property_read_bool(np, "support_cc");
	of_node_put(np);
}

static int rfc_ta_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct rfc_ta *rt;
	int ret;

	rt = devm_kzalloc(dev, sizeof(*rt), GFP_KERNEL);
	if (!rt)
		return -ENOMEM;
	rt->dev = dev;
	rt->client = client;
	mutex_init(&rt->io_lock);
	INIT_WORK(&rt->detect_work, rfc_detect_work);
	rfc_parse_dt(rt);
	i2c_set_clientdata(client, rt);

	rt->ws = wakeup_source_register(dev, "rfc_ta");
	if (!rt->ws)
		return -ENOMEM;
	rt->adapter = adapter_device_register("rfc_adapter", dev, rt, &rfc_adapter_ops, NULL);
	if (IS_ERR_OR_NULL(rt->adapter)) {
		ret = rt->adapter ? PTR_ERR(rt->adapter) : -ENOMEM;
		goto err_ws;
	}
	adapter_dev_set_drvdata(rt->adapter, rt);

	rt->chg_psy = power_supply_get_by_name("primary_chg");
	rt->psy_nb.notifier_call = rfc_psy_notifier;
	ret = power_supply_reg_notifier(&rt->psy_nb);
	if (ret < 0)
		goto err_adapter;
	schedule_work(&rt->detect_work);	/* a charger may already be plugged in */
	dev_info(dev, "rfc_adapter registered\n");
	return 0;

err_adapter:
	if (rt->chg_psy)
		power_supply_put(rt->chg_psy);
	adapter_device_unregister(rt->adapter);
err_ws:
	wakeup_source_unregister(rt->ws);
	return ret;
}

static void rfc_ta_shutdown(struct i2c_client *client)
{
	struct rfc_ta *rt = i2c_get_clientdata(client);

	power_supply_unreg_notifier(&rt->psy_nb);
	cancel_work_sync(&rt->detect_work);
	/* leave the brick at 5 V: the next boot stage expects a plain adapter */
	if (READ_ONCE(rt->attached))
		rfc_adapter_send_hardreset(rt->adapter);
}

static const struct of_device_id rfc_ta_of_match[] = {
	{ .compatible = "richtek,rfc_ta" },
	{ }
};
MODULE_DEVICE_TABLE(of, rfc_ta_of_match);

static struct i2c_driver rfc_ta_driver = {
	.driver = {
		.name = "rs4_rfc_ta",
		.of_match_table = rfc_ta_of_match,
		/* PE5.0 keeps the adapter device for its whole life: there is no unbind */
		.suppress_bind_attrs = true,
	},
	.probe = rfc_ta_probe,
	.shutdown = rfc_ta_shutdown,
};

static int __init rfc_ta_init(void)
{
	return i2c_add_driver(&rfc_ta_driver);
}
module_init(rfc_ta_init);

MODULE_DESCRIPTION("RFC fast-charge adapter over the SC8548's D+/D- bridge (itel RS4)");
MODULE_LICENSE("GPL");
