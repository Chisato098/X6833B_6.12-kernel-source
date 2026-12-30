// SPDX-License-Identifier: GPL-2.0-only
/* X6833B V908 RFC register protocol, derived from the owner's stock module.
 * Not the RS4 protocol. Real bus/policy ownership is mandatory for every op.
 */
#include <linux/crc8.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/slab.h>
#include <linux/unaligned.h>
#include "charger_class.h"
#include "charger_transsion.h"
#include "prop_ta_class.h"
#include "tran_rfc_bus.h"

#define RFC_VER 0xa0
#define RFC_FW 0xa1
#define RFC_MF 0xa2
#define RFC_DATE 0xa3
#define RFC_POWER 0xa4
#define RFC_MAX 0xa5
#define RFC_MIN 0xa6
#define RFC_OUTPUT 0xa7
#define RFC_STATUS 0xa8
#define RFC_TEMP 0xa9
#define RFC_CONTROL 0xb0
#define RFC_MODE 0xb1
#define RFC_SETTING 0xb2
#define RFC_WDT 0xb3
#define RFC_ATTEMPTS 5

struct rfc_ta {
	struct i2c_client *client;
	struct prop_ta_classdev ta;
	struct charger_device *bridge;
	struct power_supply *charger;
	struct mutex lock;
	u8 crc_table[CRC8_TABLE_SIZE];
	bool stopped, suspended, bridge_uncertain;
	int cleanup_error;
};

/* Lock order: individual RFC operation -> bus owner. Owner unregister waits
 * here until the complete operation, including bridge/USB cleanup, returns.
 */
static DEFINE_MUTEX(bus_lock);
static const struct tran_rfc_bus_owner *bus_owner;

static int supplier_status(int ret)
{
	return ret > 0 ? -EIO : ret;
}

int tran_rfc_register_bus_owner(const struct tran_rfc_bus_owner *owner)
{
	int ret = 0;

	if (!owner || !owner->dev || !owner->acquire || !owner->release)
		return -EINVAL;
	mutex_lock(&bus_lock);
	if (bus_owner)
		ret = -EBUSY;
	else {
		get_device(owner->dev);
		bus_owner = owner;
	}
	mutex_unlock(&bus_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(tran_rfc_register_bus_owner);

void tran_rfc_unregister_bus_owner(const struct tran_rfc_bus_owner *owner)
{
	if (!owner)
		return;
	mutex_lock(&bus_lock);
	if (bus_owner == owner) {
		bus_owner = NULL;
		put_device(owner->dev);
	}
	mutex_unlock(&bus_lock);
}
EXPORT_SYMBOL_GPL(tran_rfc_unregister_bus_owner);

static int online(struct rfc_ta *rfc)
{
	union power_supply_propval value;
	int ret = power_supply_get_property(rfc->charger, POWER_SUPPLY_PROP_ONLINE, &value);

	ret = supplier_status(ret);
	return ret ?: (value.intval < 0 ? -ERANGE : (value.intval ? 0 : -ENOTCONN));
}

static int begin(struct rfc_ta *rfc, u32 mv, u32 ma)
{
	const struct tran_rfc_bus_owner *owner;
	int ret, cleanup;

	mutex_lock(&rfc->lock);
	if (rfc->stopped || rfc->suspended) {
		ret = rfc->stopped ? -ESHUTDOWN : -EHOSTDOWN;
		goto unlock;
	}
	mutex_lock(&bus_lock);
	owner = bus_owner;
	if (!owner || !try_module_get(owner->owner)) {
		ret = -ENODEV;
		goto bus_unlock;
	}
	ret = online(rfc);
	if (ret)
		goto module_put;
	ret = supplier_status(owner->acquire(owner->data, &rfc->client->dev, mv, ma));
	if (ret)
		goto module_put;
	/* An uncertain bridge-disable is latched; recovery must succeed before
	 * any new packet, even when a different logical operation owns the bus.
	 */
	if (rfc->bridge_uncertain) {
		ret = supplier_status(charger_dev_i2c_trans(rfc->bridge, false));
		if (ret) {
			rfc->cleanup_error = ret;
			cleanup = supplier_status(owner->release(owner->data, &rfc->client->dev));
			if (cleanup)
				dev_err_ratelimited(&rfc->client->dev,
					"bus release after bridge recovery failure: %d\n", cleanup);
			goto module_put;
		}
		rfc->bridge_uncertain = false;
	}
	rfc->cleanup_error = 0;
	pm_stay_awake(&rfc->client->dev);
	return 0;
module_put:
	module_put(owner->owner);
bus_unlock:
	mutex_unlock(&bus_lock);
unlock:
	mutex_unlock(&rfc->lock);
	return ret;
}

static int finish(struct rfc_ta *rfc, int ret)
{
	const struct tran_rfc_bus_owner *owner = bus_owner;
	int cleanup = supplier_status(owner->release(owner->data, &rfc->client->dev));

	if (cleanup) {
		rfc->cleanup_error = cleanup;
		dev_err_ratelimited(&rfc->client->dev, "RFC bus release failed: %d\n", cleanup);
	}
	module_put(owner->owner);
	mutex_unlock(&bus_lock);
	pm_relax(&rfc->client->dev);
	mutex_unlock(&rfc->lock);
	return ret ?: cleanup;
}

/* Every attempted enable gets a checked disable, even after an enable error.
 * Keep byte counts exact; the stock driver accidentally accepted short I/O.
 */
static int packet(struct rfc_ta *rfc, u8 reg, void *data, u8 len, bool write)
{
	u8 frame[11], reply[9];
	int ret = -EIO, cleanup, attempt, count;

	if (!len || len > 8)
		return -EINVAL;
	for (attempt = 0; attempt < RFC_ATTEMPTS; attempt++) {
		ret = online(rfc);
		if (ret)
			return ret;
		ret = supplier_status(charger_dev_i2c_trans(rfc->bridge, true));
		if (!ret) {
			frame[0] = reg;
			if (write) {
				frame[1] = len;
				memcpy(frame + 2, data, len);
				frame[len + 2] = crc8(rfc->crc_table, frame, len + 2, 0);
				count = len + 3;
			} else {
				frame[1] = crc8(rfc->crc_table, frame, 1, 0);
				count = 2;
			}
			ret = i2c_master_send(rfc->client, frame, count);
			ret = ret < 0 ? ret : (ret == count ? 0 : -EIO);
			if (!ret && !write) {
				usleep_range(800, 1000);
				ret = i2c_master_recv(rfc->client, reply, len + 1);
				ret = ret < 0 ? ret : (ret == len + 1 ? 0 : -EIO);
				if (!ret && crc8(rfc->crc_table, reply, len, 0) != reply[len])
					ret = -EBADMSG;
			}
		}
		cleanup = supplier_status(charger_dev_i2c_trans(rfc->bridge, false));
		usleep_range(800, 1000);
		if (cleanup) {
			rfc->bridge_uncertain = true;
			rfc->cleanup_error = cleanup;
			dev_err_ratelimited(&rfc->client->dev, "RFC bridge release failed: %d\n", cleanup);
			return ret ?: cleanup;
		}
		if (!ret) {
			ret = online(rfc);
			if (!ret && !write)
				memcpy(data, reply, len);
			return ret;
		}
		if (ret == -ENODEV || ret == -EOPNOTSUPP)
			break;
		if (attempt + 1 < RFC_ATTEMPTS)
			msleep(10);
	}
	return ret;
}

static int read_word(struct rfc_ta *rfc, u8 reg, u32 *value)
{
	__le32 raw;
	int ret = packet(rfc, reg, &raw, sizeof(raw), false);

	if (!ret)
		*value = le32_to_cpu(raw);
	return ret;
}

static struct rfc_ta *to_rfc(struct prop_ta_classdev *ta)
{
	return container_of(ta, struct rfc_ta, ta);
}

static int get_field(struct prop_ta_classdev *ta, u8 reg, u8 len, u8 shift, u32 mask, u32 *out)
{
	struct rfc_ta *rfc = to_rfc(ta);
	u8 raw[4] = { 0 };
	u32 value;
	int ret = begin(rfc, 0, 0);

	if (ret)
		return ret;
	ret = packet(rfc, reg, raw, len, false);
	value = (get_unaligned_le32(raw) >> shift) & mask;
	ret = finish(rfc, ret);
	if (!ret)
		*out = value;
	return ret;
}

#define RFC_FIELD(name, reg, len, shift, mask) \
static int name(struct prop_ta_classdev *ta, u32 *out) \
{ return get_field(ta, reg, len, shift, mask, out); }

RFC_FIELD(get_min_voltage, RFC_MIN, 4, 0, 0xffff)
RFC_FIELD(get_max_voltage, RFC_MAX, 4, 0, 0xffff)
RFC_FIELD(get_min_current, RFC_MIN, 4, 16, 0xffff)
RFC_FIELD(get_max_current, RFC_MAX, 4, 16, 0xffff)
RFC_FIELD(get_voltage, RFC_OUTPUT, 4, 0, 0xffff)
RFC_FIELD(get_output_current, RFC_OUTPUT, 4, 16, 0xffff)
RFC_FIELD(get_status, RFC_STATUS, 4, 0, U32_MAX)
RFC_FIELD(get_temp1, RFC_TEMP, 2, 0, 0xff)
RFC_FIELD(get_temp2, RFC_TEMP, 2, 8, 0xff)

static int get_blob(struct prop_ta_classdev *ta, u8 reg, u8 width, u8 *out, u32 len)
{
	struct rfc_ta *rfc = to_rfc(ta);
	u8 raw[8];
	int ret = begin(rfc, 0, 0);

	if (ret)
		return ret;
	ret = packet(rfc, reg, raw, width, false);
	ret = finish(rfc, ret);
	if (!ret)
		memcpy(out, raw, min_t(u32, len, width));
	return ret;
}

#define RFC_BLOB(name, reg, width) \
static int name(struct prop_ta_classdev *ta, u8 *out, u32 len) \
{ return get_blob(ta, reg, width, out, len); }

RFC_BLOB(get_version, RFC_VER, 4)
RFC_BLOB(get_firmware, RFC_FW, 4)
RFC_BLOB(get_manufacturer, RFC_MF, 8)
RFC_BLOB(get_date, RFC_DATE, 4)

static int write_verified(struct rfc_ta *rfc, u8 reg, u32 value, u8 len)
{
	u8 raw[4], check[4];
	int attempt, ret = -EIO;

	put_unaligned_le32(value, raw);
	for (attempt = 0; attempt < RFC_ATTEMPTS; attempt++) {
		ret = packet(rfc, reg, raw, len, true);
		if (!ret)
			ret = packet(rfc, reg, check, len, false);
		if (!ret && !memcmp(raw, check, len))
			return 0;
		if (!ret)
			ret = -EIO;
		if (rfc->bridge_uncertain || ret == -ENOTCONN || ret == -ENODEV || ret == -EOPNOTSUPP)
			return ret;
		if (attempt + 1 < RFC_ATTEMPTS)
			usleep_range(20, 40);
	}
	return ret;
}

static int set_value(struct prop_ta_classdev *ta, u8 reg, u8 len, u32 value, u32 mask,
		     u32 mv, u32 ma)
{
	struct rfc_ta *rfc = to_rfc(ta);
	u8 raw[4] = { 0 };
	u32 previous;
	int ret = begin(rfc, mv, ma);

	if (ret)
		return ret;
	if (mask != U32_MAX) {
		ret = packet(rfc, reg, raw, len, false);
		if (ret)
			return finish(rfc, ret);
		previous = get_unaligned_le32(raw);
		value = (previous & ~mask) | (value & mask);
	}
	ret = write_verified(rfc, reg, value, len);
	return finish(rfc, ret);
}

static int set_voltage(struct prop_ta_classdev *ta, u32 mv)
{
	if (!mv || mv > U16_MAX)
		return -ERANGE;
	return set_value(ta, RFC_SETTING, 4, mv, 0xffff, mv, 0);
}

static int set_current(struct prop_ta_classdev *ta, u32 ma)
{
	if (ma > U16_MAX)
		return -ERANGE;
	return set_value(ta, RFC_SETTING, 4, ma << 16, 0xffff0000, 0, ma);
}

static int set_voltage_current(struct prop_ta_classdev *ta, u32 mv, u32 ma)
{
	if (!mv || mv > U16_MAX || ma > U16_MAX)
		return -ERANGE;
	return set_value(ta, RFC_SETTING, 4, mv | (ma << 16), U32_MAX, mv, ma);
}

static int set_mode(struct prop_ta_classdev *ta, u32 mode)
{
	if (mode > U8_MAX)
		return -ERANGE;
	return set_value(ta, RFC_MODE, 1, mode, U32_MAX, 0, 0);
}

static int set_control(struct prop_ta_classdev *ta, u32 control)
{
	if (control > 1)
		return -ERANGE;
	return set_value(ta, RFC_CONTROL, 1, control, U32_MAX, 0, 0);
}

static int control_supported(struct prop_ta_classdev *ta, bool *supported)
{
	u32 value;
	int ret = get_field(ta, RFC_STATUS, 4, 29, 1, &value);

	if (!ret)
		*supported = value;
	return ret;
}

static int get_output(struct prop_ta_classdev *ta, u32 *mv, u32 *ma)
{
	u32 value;
	int ret = get_field(ta, RFC_OUTPUT, 4, 0, U32_MAX, &value);

	if (!ret) {
		*mv = value & 0xffff;
		*ma = value >> 16;
	}
	return ret;
}

static int enable_wdt(struct prop_ta_classdev *ta, bool enable)
{
	return set_value(ta, RFC_MODE, 1, enable ? BIT(1) : 0, BIT(1), 0, 0);
}

static int set_wdt(struct prop_ta_classdev *ta, u32 ms)
{
	if (!ms || ms > U16_MAX)
		return -ERANGE;
	return set_value(ta, RFC_WDT, 2, ms, U32_MAX, 0, 0);
}

static int get_power(struct prop_ta_classdev *ta, u32 *power)
{
	u32 value;
	int ret = get_field(ta, RFC_POWER, 2, 0, 0xffff, &value);

	if (!ret)
		*power = value / 10;
	return ret;
}

static int get_duration(struct prop_ta_classdev *ta, u32 *duration)
{
	struct rfc_ta *rfc = to_rfc(ta);
	u32 status, power;
	u8 raw[2];
	int ret = begin(rfc, 0, 0);

	if (ret)
		return ret;
	ret = read_word(rfc, RFC_STATUS, &status);
	if (!ret && ((status >> 12) & 0xf))
		status = ((status >> 12) & 0xf) * 60;
	else if (!ret) {
		ret = packet(rfc, RFC_POWER, raw, 2, false);
		if (!ret) {
			power = get_unaligned_le16(raw) / 10;
			switch (power) {
			case 25: status = 1800; break;
			case 33: status = 1200; break;
			case 45: status = 900; break;
			case 120: status = 180; break;
			case 180: status = 60; break;
			default: status = 300; break;
			}
		}
	}
	ret = finish(rfc, ret);
	if (!ret)
		*duration = status;
	return ret;
}

static const struct prop_ta_ops rfc_ops = {
	.get_verinfo = get_version, .get_fwcode = get_firmware,
	.get_mfinfo = get_manufacturer, .get_datecode = get_date,
	.get_min_voltage = get_min_voltage, .get_max_voltage = get_max_voltage,
	.get_min_current = get_min_current, .get_max_current = get_max_current,
	.get_output_voltage = get_voltage, .get_output_current = get_output_current,
	.get_status = get_status, .get_temp1 = get_temp1, .get_temp2 = get_temp2,
	.set_output_control = set_control, .get_output_control_support = control_supported,
	.set_mode = set_mode, .set_voltage = set_voltage, .set_current = set_current,
	.set_voltage_current = set_voltage_current, .get_output_voltage_current = get_output,
	.enable_wdt = enable_wdt, .set_wdt = set_wdt,
	.get_power_limit = get_power, .get_max_power_duration = get_duration,
	/* Stock's authentication callback only logs and returns success. It is
	 * intentionally NOT represented as successful authentication here.
	 */
};

static void put_bridge(void *data)
{
	struct charger_device *bridge = data;

	put_device(&bridge->dev);
}

static void put_charger(void *data)
{
	power_supply_put(data);
}

static int rfc_probe(struct i2c_client *client)
{
	struct rfc_ta *rfc;
	int ret;

	if (!of_property_read_bool(client->dev.of_node, "transsion,experimental-port"))
		return -EPERM;
	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C))
		return -EOPNOTSUPP;
	rfc = devm_kzalloc(&client->dev, sizeof(*rfc), GFP_KERNEL);
	if (!rfc)
		return -ENOMEM;
	rfc->client = client;
	mutex_init(&rfc->lock);
	crc8_populate_msb(rfc->crc_table, 0x07);
	rfc->bridge = get_charger_by_name("primary_dvchg");
	if (!rfc->bridge)
		return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(&client->dev, put_bridge, rfc->bridge);
	if (ret)
		return ret;
	rfc->charger = power_supply_get_by_name("charger");
	if (!rfc->charger)
		return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(&client->dev, put_charger, rfc->charger);
	if (ret)
		return ret;
	rfc->ta.name = "rfc_ta";
	rfc->ta.ops = &rfc_ops;
	i2c_set_clientdata(client, rfc);
	/* No mux pin is selected merely by probing. That is the real lease
	 * owner's task, including normal-USB restoration on every failure.
	 */
	return devm_prop_ta_classdev_register(&client->dev, &rfc->ta);
}

static void rfc_stop(struct i2c_client *client)
{
	struct rfc_ta *rfc = i2c_get_clientdata(client);

	mutex_lock(&rfc->lock);
	rfc->stopped = true;
	mutex_unlock(&rfc->lock);
}

static int rfc_suspend(struct device *dev)
{
	struct rfc_ta *rfc = dev_get_drvdata(dev);

	mutex_lock(&rfc->lock);
	rfc->suspended = true;
	mutex_unlock(&rfc->lock);
	return 0;
}

static int rfc_resume(struct device *dev)
{
	struct rfc_ta *rfc = dev_get_drvdata(dev);

	mutex_lock(&rfc->lock);
	rfc->suspended = false;
	mutex_unlock(&rfc->lock);
	return 0;
}
static DEFINE_SIMPLE_DEV_PM_OPS(rfc_pm, rfc_suspend, rfc_resume);

static const struct of_device_id rfc_match[] = {
	{ .compatible = "transsion,x6833b-rfc-ta" },
	{ .compatible = "richtek,rfc_ta" }, { },
};
MODULE_DEVICE_TABLE(of, rfc_match);

static const struct i2c_device_id rfc_ids[] = {
	{ "rfc_ta", 0 }, { },
};
MODULE_DEVICE_TABLE(i2c, rfc_ids);

static struct i2c_driver rfc_driver = {
	.id_table = rfc_ids,
	.probe = rfc_probe, .remove = rfc_stop, .shutdown = rfc_stop,
	.driver = { .name = "rfc_ta", .of_match_table = rfc_match, .pm = pm_sleep_ptr(&rfc_pm) },
};
module_i2c_driver(rfc_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Experimental X6833B V908 RFC protocol; real bus/policy owner required");
