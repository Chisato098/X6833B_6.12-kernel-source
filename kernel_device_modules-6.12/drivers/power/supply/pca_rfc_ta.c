// SPDX-License-Identifier: GPL-2.0-only
/* X6833B RFC adapter wrapper. Never overlay the 5.10 charger/USB private data. */
#include <linux/atomic.h>
#include <linux/device.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/sysfs.h>
#include <linux/unaligned.h>
#include "adapter_class.h"
#include "prop_ta_class.h"

struct pca_rfc {
	struct device *dev;
	struct adapter_device *adapter, *pd;
	struct prop_ta_classdev *ta;
	struct notifier_block notifier;
	struct mutex lock;
	atomic_t generation, hardresets;
	u32 vstep, istep, igap, cv_gap, duration;
	struct adapter_auth_data caps;
	int auth_generation;
	bool stopping, authenticated;
	bool support_cc, support_meas, support_status, power_limited, require_s65w;
};

static struct pca_rfc *pca_data(struct adapter_device *adapter)
{
	return dev_get_drvdata(&adapter->dev);
}

static int normalized(int ret)
{
	return ret > 0 ? -EIO : ret;
}

static int usable(struct pca_rfc *pca)
{
	if (pca->stopping)
		return -ESHUTDOWN;
	if (atomic_read(&pca->hardresets) >= 5)
		return -EAGAIN;
	return 0;
}

static int generation_result(struct pca_rfc *pca, int generation, int ret)
{
	return ret ?: (generation == atomic_read(&pca->generation) ? 0 : -ESTALE);
}

/* Receive the genuine TCPC detach/hard-reset events through its existing PD
 * adapter owner, avoiding another client of a configuration-dependent private
 * tcpc_device layout. The current adapter_event names replace old numeric IDs.
 */
static int pd_event(struct notifier_block *nb, unsigned long event, void *data)
{
	struct pca_rfc *pca = container_of(nb, struct pca_rfc, notifier);

	if (event == TA_DETACH) {
		atomic_set(&pca->hardresets, 0);
		atomic_inc(&pca->generation);
	} else if (event == TA_HARD_RESET) {
		if (atomic_read(&pca->hardresets) < 5)
			atomic_inc(&pca->hardresets);
		atomic_inc(&pca->generation);
	}
	return NOTIFY_OK;
}

static int pca_status(struct adapter_device *adapter, struct adapter_status *out)
{
	struct pca_rfc *pca = pca_data(adapter);
	struct adapter_status status = { 0 };
	u32 value, temp;
	int generation, ret;

	mutex_lock(&pca->lock);
	generation = atomic_read(&pca->generation);
	ret = usable(pca);
	if (!ret)
		ret = normalized(prop_ta_device_get_status(pca->ta, &value));
	if (!ret)
		ret = normalized(prop_ta_device_get_temp1(pca->ta, &temp));
	ret = generation_result(pca, generation, ret);
	if (!ret) {
		if (temp > INT_MAX)
			ret = -ERANGE;
		else {
			status.temperature = temp;
			status.ocp = !!(value & BIT(20));
			status.otp = !!(value & (BIT(17) | BIT(18)));
			status.ovp = !!(value & BIT(16));
			*out = status;
		}
	}
	mutex_unlock(&pca->lock);
	return ret;
}

static int pca_output(struct adapter_device *adapter, int *mv, int *ma)
{
	struct pca_rfc *pca = pca_data(adapter);
	u32 voltage, current_ma;
	int generation, ret;

	mutex_lock(&pca->lock);
	generation = atomic_read(&pca->generation);
	ret = usable(pca);
	if (!ret)
		ret = normalized(prop_ta_device_get_output_voltage_current(pca->ta, &voltage, &current_ma));
	ret = generation_result(pca, generation, ret);
	if (!ret) {
		if (voltage > INT_MAX || current_ma > INT_MAX)
			ret = -ERANGE;
		else {
			*mv = voltage;
			*ma = current_ma;
		}
	}
	mutex_unlock(&pca->lock);
	return ret;
}

static int pca_authenticate(struct adapter_device *adapter, struct adapter_auth_data *out)
{
	struct pca_rfc *pca = pca_data(adapter);
	struct adapter_auth_data caps = *out;
	u32 min_mv, max_mv, max_ma, power, duration;
	u8 firmware[4];
	int generation, ret;

	if (caps.vcap_min <= 0 || caps.vcap_max < caps.vcap_min || caps.icap_min < 0)
		return -EINVAL;
	mutex_lock(&pca->lock);
	pca->authenticated = false;
	generation = atomic_read(&pca->generation);
	ret = usable(pca);
	/* No stock manufacturer-string shortcut or fabricated authentication. */
	if (!ret)
		ret = normalized(prop_ta_device_authentication(pca->ta));
	if (!ret)
		ret = normalized(prop_ta_device_get_fwcode(pca->ta, firmware, sizeof(firmware)));
	if (!ret)
		ret = normalized(prop_ta_device_get_min_voltage(pca->ta, &min_mv));
	if (!ret)
		ret = normalized(prop_ta_device_get_max_voltage(pca->ta, &max_mv));
	if (!ret)
		ret = normalized(prop_ta_device_get_max_current(pca->ta, &max_ma));
	if (!ret)
		ret = normalized(prop_ta_device_get_power_limit(pca->ta, &power));
	if (!ret)
		ret = normalized(prop_ta_device_get_max_power_duration(pca->ta, &duration));
	ret = generation_result(pca, generation, ret);
	if (ret)
		goto out;
	if (!min_mv || max_mv < min_mv || max_mv > INT_MAX || !max_ma || max_ma > INT_MAX ||
	    !power || power > U8_MAX || !duration) {
		ret = -ERANGE;
		goto out;
	}
	if (min_mv > caps.vcap_min || max_mv < caps.vcap_max || max_ma < caps.icap_min ||
	    (pca->require_s65w && max_mv < 12001)) {
		ret = -EOPNOTSUPP;
		goto out;
	}
	caps.vta_min = min_mv;
	caps.vta_max = max_mv;
	caps.ita_max = max_ma;
	caps.pwr_lmt = pca->power_limited;
	caps.pdp = power;
	caps.support_meas_cap = pca->support_meas;
	caps.support_status = pca->support_status;
	caps.support_cc = pca->support_cc;
	caps.vta_step = pca->vstep;
	caps.ita_step = pca->istep;
	caps.ita_gap_per_vstep = pca->igap;
	pca->caps = caps;
	pca->duration = duration;
	pca->auth_generation = generation;
	pca->authenticated = true;
	*out = caps;
out:
	mutex_unlock(&pca->lock);
	return ret;
}

static int pca_set_cap(struct adapter_device *adapter, enum adapter_cap_type type, int mv, int ma)
{
	struct pca_rfc *pca = pca_data(adapter);
	int generation, ret;

	if (type != MTK_PD && type != MTK_PD_APDO && type != MTK_PD_APDO_START)
		return -EOPNOTSUPP;
	if (mv <= 0 || ma < 0)
		return -EINVAL;
	mutex_lock(&pca->lock);
	generation = atomic_read(&pca->generation);
	ret = usable(pca);
	if (!ret && (!pca->authenticated || pca->auth_generation != generation))
		ret = -EACCES;
	if (!ret && (mv < pca->caps.vta_min || mv > pca->caps.vta_max || ma > pca->caps.ita_max))
		ret = -ERANGE;
	if (!ret)
		ret = normalized(prop_ta_device_set_voltage_current(pca->ta, mv, ma));
	ret = generation_result(pca, generation, ret);
	mutex_unlock(&pca->lock);
	return ret;
}

static int pca_is_cc(struct adapter_device *adapter, bool *cc)
{
	struct pca_rfc *pca = pca_data(adapter);
	u32 value;
	int generation, ret;

	mutex_lock(&pca->lock);
	generation = atomic_read(&pca->generation);
	ret = usable(pca);
	if (!ret)
		ret = normalized(prop_ta_device_get_status(pca->ta, &value));
	ret = generation_result(pca, generation, ret);
	if (!ret)
		*cc = !!(value & BIT(0));
	mutex_unlock(&pca->lock);
	return ret;
}

static int pca_set_wdt(struct adapter_device *adapter, u32 ms)
{
	struct pca_rfc *pca = pca_data(adapter);
	int ret;

	mutex_lock(&pca->lock);
	ret = usable(pca);
	if (!ret)
		ret = normalized(prop_ta_device_set_wdt(pca->ta, ms));
	mutex_unlock(&pca->lock);
	return ret;
}

static int pca_enable_wdt(struct adapter_device *adapter, bool enable)
{
	struct pca_rfc *pca = pca_data(adapter);
	int ret;

	mutex_lock(&pca->lock);
	/* Disable remains available after the five-hard-reset refusal. */
	ret = pca->stopping ? -ESHUTDOWN : (enable ? usable(pca) : 0);
	if (!ret)
		ret = normalized(prop_ta_device_enable_wdt(pca->ta, enable));
	mutex_unlock(&pca->lock);
	return ret;
}

static int pca_hardreset(struct adapter_device *adapter)
{
	struct pca_rfc *pca = pca_data(adapter);
	int ret, voltage_ret;

	mutex_lock(&pca->lock);
	if (pca->stopping) {
		mutex_unlock(&pca->lock);
		return -ESHUTDOWN;
	}
	pca->authenticated = false;
	ret = normalized(prop_ta_device_enable_wdt(pca->ta, false));
	/* Stock RFC "hardreset" is a watchdog-off then5300mV/3000mA request,
	 * not a TCPC hard-reset packet. Preserve both attempts and their errors.
	 */
	voltage_ret = normalized(prop_ta_device_set_voltage_current(pca->ta, 5300, 3000));
	if (voltage_ret)
		dev_warn(pca->dev, "RFC reset voltage request failed: %d\n", voltage_ret);
	mutex_unlock(&pca->lock);
	return ret ?: voltage_ret;
}

static const struct adapter_ops pca_ops = {
	.get_status = pca_status, .set_cap = pca_set_cap, .get_output = pca_output,
	.authentication = pca_authenticate, .is_cc = pca_is_cc,
	.set_wdt = pca_set_wdt, .enable_wdt = pca_enable_wdt, .send_hardreset = pca_hardreset,
};

static ssize_t ta_firmware_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct pca_rfc *pca = dev_get_drvdata(dev);
	u8 firmware[4];
	int ret;

	mutex_lock(&pca->lock);
	ret = usable(pca);
	if (!ret)
		ret = normalized(prop_ta_device_get_fwcode(pca->ta, firmware, sizeof(firmware)));
	mutex_unlock(&pca->lock);
	return ret ?: sysfs_emit(buf, "%08x\n", get_unaligned_le32(firmware));
}
static DEVICE_ATTR_RO(ta_firmware);

static struct attribute *pca_attrs[] = { &dev_attr_ta_firmware.attr, NULL };
ATTRIBUTE_GROUPS(pca);

static void put_adapter(void *data)
{
	struct adapter_device *adapter = data;

	put_device(&adapter->dev);
}

static void put_ta(void *data)
{
	prop_ta_device_put(data);
}

static int read_step(struct device_node *node, const char *name, u32 *step)
{
	int ret = of_property_read_u32(node, name, step);

	return ret ?: (!*step || *step > INT_MAX ? -ERANGE : 0);
}

static int pca_probe(struct platform_device *pdev)
{
	struct device_node *node = pdev->dev.of_node;
	struct pca_rfc *pca;
	const char *name;
	int ret;

	if (!of_property_read_bool(node, "transsion,experimental-port"))
		return -EPERM;
	ret = of_property_read_string(node, "adapter_name", &name);
	if (ret)
		return ret;
	pca = devm_kzalloc(&pdev->dev, sizeof(*pca), GFP_KERNEL);
	if (!pca)
		return -ENOMEM;
	pca->dev = &pdev->dev;
	mutex_init(&pca->lock);
	atomic_set(&pca->generation, 1);
	atomic_set(&pca->hardresets, 0);
	ret = read_step(node, "vta_step", &pca->vstep);
	if (!ret)
		ret = read_step(node, "ita_step", &pca->istep);
	if (!ret)
		ret = read_step(node, "ita_gap_per_vstep", &pca->igap);
	if (!ret)
		ret = read_step(node, "ita_gap_cv_mode", &pca->cv_gap);
	if (ret)
		return ret;
	pca->support_cc = of_property_read_bool(node, "support_cc");
	pca->support_meas = of_property_read_bool(node, "support_meas_cap");
	pca->support_status = of_property_read_bool(node, "support_status");
	pca->power_limited = of_property_read_bool(node, "pwr_lmt");
	pca->require_s65w = of_property_read_bool(node, "support_s65w");
	pca->ta = prop_ta_device_get_by_name("rfc_ta");
	if (!pca->ta)
		return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(&pdev->dev, put_ta, pca->ta);
	if (ret)
		return ret;
	pca->pd = get_adapter_by_name("pd_adapter");
	if (!pca->pd)
		return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(&pdev->dev, put_adapter, pca->pd);
	if (ret)
		return ret;
	if (!pca->pd->dev.parent || !pca->ta->dev->parent)
		return -ENODEV;
	if (!device_link_add(&pdev->dev, pca->pd->dev.parent, DL_FLAG_AUTOREMOVE_CONSUMER) ||
	    !device_link_add(&pdev->dev, pca->ta->dev->parent, DL_FLAG_AUTOREMOVE_CONSUMER))
		return -ENOMEM;
	pca->notifier.notifier_call = pd_event;
	ret = register_adapter_device_notifier(pca->pd, &pca->notifier);
	if (ret)
		return ret;
	pca->adapter = adapter_device_register(name, &pdev->dev, pca, &pca_ops, NULL);
	if (IS_ERR(pca->adapter)) {
		ret = PTR_ERR(pca->adapter);
		unregister_adapter_device_notifier(pca->pd, &pca->notifier);
		return ret;
	}
	platform_set_drvdata(pdev, pca);
	return 0;
}

static void pca_remove(struct platform_device *pdev)
{
	struct pca_rfc *pca = platform_get_drvdata(pdev);

	mutex_lock(&pca->lock);
	pca->stopping = true;
	pca->authenticated = false;
	mutex_unlock(&pca->lock);
	adapter_device_unregister(pca->adapter);
	unregister_adapter_device_notifier(pca->pd, &pca->notifier);
}

static const struct of_device_id pca_match[] = {
	{ .compatible = "richtek,pca_rfc_ta" }, { },
};
MODULE_DEVICE_TABLE(of, pca_match);

static struct platform_driver pca_driver = {
	.probe = pca_probe, .remove = pca_remove,
	.driver = { .name = "pca_rfc_ta", .of_match_table = pca_match, .dev_groups = pca_groups },
};
module_platform_driver(pca_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Experimental X6833B RFC adapter wrapper; factory/bus integration pending");
