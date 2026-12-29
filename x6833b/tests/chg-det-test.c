// SPDX-License-Identifier: GPL-2.0-only
/* Disposable QEMU only. Real IIO/regmap/power-supply APIs, RAM-backed providers. */
#include <linux/delay.h>
#include <linux/iio/driver.h>
#include <linux/iio/iio.h>
#include <linux/iio/machine.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regmap.h>

static int adc_value = 400;
static int adc_error;
static int pmic_error;
static unsigned int pmic_value = BIT(5);
static atomic_t online_calls = ATOMIC_INIT(0);
static int online_value = -1;
static struct irq_domain *domain;
static unsigned int test_irq;
static struct platform_device *parent;
static struct iio_dev *adc;
static struct regmap *map;
static struct power_supply *charger;
static bool adc_registered, mapping_registered;
static unsigned int cases;
module_param(cases, uint, 0444);

static int read_adc(struct iio_dev *dev, const struct iio_chan_spec *channel,
		    int *value, int *value2, long mask)
{
	if (adc_error)
		return adc_error;
	if (mask != IIO_CHAN_INFO_PROCESSED)
		return -EINVAL;
	*value = adc_value;
	return IIO_VAL_INT;
}

static const struct iio_info adc_info = { .read_raw = read_adc };
static const struct iio_chan_spec channel = {
	.type = IIO_VOLTAGE,
	.indexed = 1,
	.channel = 0,
	.datasheet_name = "fixture_vbus",
	.info_mask_separate = BIT(IIO_CHAN_INFO_PROCESSED),
};
static struct iio_map channels[] = {
	{ .adc_channel_label = "fixture_vbus", .consumer_dev_name = "mtk-charger-detection",
	  .consumer_channel = "pmic_vbus" },
	{},
};

static int reg_read(void *data, unsigned int reg, unsigned int *value)
{
	if (reg != 0xa88)
		return -EINVAL;
	if (pmic_error)
		return pmic_error;
	*value = pmic_value;
	return 0;
}

static const struct regmap_bus bus = { .reg_read = reg_read };
static const struct regmap_config map_config = {
	.reg_bits = 16, .val_bits = 16, .reg_stride = 2, .max_register = 0xa88,
};
static enum power_supply_property properties[] = {
	POWER_SUPPLY_PROP_ONLINE, POWER_SUPPLY_PROP_TYPE, POWER_SUPPLY_PROP_USB_TYPE,
};

static int get_charger(struct power_supply *psy, enum power_supply_property prop,
		       union power_supply_propval *value)
{
	switch (prop) {
	case POWER_SUPPLY_PROP_ONLINE:
		value->intval = 1;
		break;
	case POWER_SUPPLY_PROP_TYPE:
		value->intval = POWER_SUPPLY_TYPE_USB;
		break;
	case POWER_SUPPLY_PROP_USB_TYPE:
		value->intval = POWER_SUPPLY_USB_TYPE_DCP;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static int set_charger(struct power_supply *psy, enum power_supply_property prop,
		       const union power_supply_propval *value)
{
	if (prop != POWER_SUPPLY_PROP_ONLINE)
		return -EINVAL;
	WRITE_ONCE(online_value, value->intval);
	atomic_inc(&online_calls);
	return 0;
}

static const struct power_supply_desc charger_desc = {
	.name = "charger", .type = POWER_SUPPLY_TYPE_USB,
	.properties = properties, .num_properties = ARRAY_SIZE(properties),
	.get_property = get_charger, .set_property = set_charger,
};

static void mask_irq(struct irq_data *data) {}
static void unmask_irq(struct irq_data *data) {}

static int set_irq_type(struct irq_data *data, unsigned int type)
{
	return type == IRQ_TYPE_LEVEL_HIGH ? 0 : -EINVAL;
}

/* Deliberately NOT IRQCHIP_ONESHOT_SAFE: the consumer must request ONESHOT. */
static struct irq_chip chip = {
	.name = "recovery-pmic-fixture", .irq_mask = mask_irq, .irq_unmask = unmask_irq,
	.irq_set_type = set_irq_type,
};

static int map_irq(struct irq_domain *d, unsigned int irq, irq_hw_number_t hw)
{
	irq_set_chip_and_handler(irq, &chip, handle_simple_irq);
	irq_set_noprobe(irq);
	return 0;
}

static const struct irq_domain_ops irq_ops = { .map = map_irq };

static const struct property_entry irq_properties[] = {
	PROPERTY_ENTRY_BOOL("vcdt_int_active"),
	{},
};

/* mode: 0 = inactive, 1 = missing IRQ, 2 = active RAM-backed IRQ. */
static struct platform_device *new_child(unsigned int mode)
{
	const struct resource resource = {
		.name = "CHRDET", .start = test_irq, .end = test_irq, .flags = IORESOURCE_IRQ,
	};
	const struct platform_device_info info = {
		.parent = &parent->dev,
		.name = "mtk-charger-detection",
		.id = -1,
		.properties = mode ? irq_properties : NULL,
		.res = mode == 2 ? &resource : NULL,
		.num_res = mode == 2 ? 1 : 0,
	};

	return platform_device_register_full(&info);
}

static bool wait_online(int before)
{
	for (int i = 0; i < 50; i++) {
		if (atomic_read(&online_calls) > before)
			return true;
		msleep(10);
	}
	return false;
}

static int test_active_irq(void)
{
	struct platform_device *child;
	int before = atomic_read(&online_calls), ret = -EINVAL;

	child = new_child(2);
	if (IS_ERR(child))
		return PTR_ERR(child);
	if (!device_is_bound(&child->dev) || !wait_online(before))
		goto remove;
	cases++;
	msleep(30);
	before = atomic_read(&online_calls);
	if (generic_handle_irq_safe(test_irq))
		goto remove;
	synchronize_irq(test_irq);
	if (atomic_read(&online_calls) <= before || READ_ONCE(online_value) != 1)
		goto remove;
	cases++;

	/* A failed register read must not emit an unplug/ONLINE=0 transition. */
	before = atomic_read(&online_calls);
	pmic_error = -EIO;
	if (generic_handle_irq_safe(test_irq))
		goto remove;
	synchronize_irq(test_irq);
	if (atomic_read(&online_calls) != before)
		goto remove;
	pmic_error = 0;
	cases++;

	pmic_value = 0;
	if (generic_handle_irq_safe(test_irq))
		goto remove;
	synchronize_irq(test_irq);
	if (READ_ONCE(online_value) != 0)
		goto remove;
	pmic_value = BIT(5);
	cases++;

	before = atomic_read(&online_calls);
	power_supply_changed(charger);
	if (!wait_online(before) || READ_ONCE(online_value) != 1)
		goto remove;
	cases++;
	/* Also cover removal while a notifier-originated work item is pending. */
	power_supply_changed(charger);
	ret = 0;
remove:
	pmic_error = 0;
	pmic_value = BIT(5);
	platform_device_unregister(child);
	return ret;
}

static int run_tests(void)
{
	static const int samples[] = { 0, 1, 400, 1000, 2000, INT_MAX / 369 };
	struct platform_device *child;
	struct power_supply *psy;
	union power_supply_propval value;
	int ret, pass, i;

	/* A missing ADC must not leave a partial supply/notifier behind. */
	child = new_child(false);
	if (IS_ERR(child))
		return PTR_ERR(child);
	ret = device_is_bound(&child->dev) ? -EINVAL : 0;
	platform_device_unregister(child);
	if (ret)
		return ret;
	cases++;

	adc = iio_device_alloc(&parent->dev, 0);
	if (!adc)
		return -ENOMEM;
	adc->name = "recovery-vbus-fixture";
	adc->info = &adc_info;
	adc->channels = &channel;
	adc->num_channels = 1;
	adc->modes = INDIO_DIRECT_MODE;
	ret = iio_device_register(adc);
	if (ret)
		return ret;
	adc_registered = true;
	ret = iio_map_array_register(adc, channels);
	if (ret)
		return ret;
	mapping_registered = true;
	/* Missing BC1.2 supply must defer without leaving a registered consumer. */
	child = new_child(false);
	if (IS_ERR(child))
		return PTR_ERR(child);
	ret = device_is_bound(&child->dev) ? -EINVAL : 0;
	platform_device_unregister(child);
	if (ret)
		return ret;
	cases++;
	charger = power_supply_register(&parent->dev, &charger_desc, NULL);
	if (IS_ERR(charger))
		return PTR_ERR(charger);
	domain = irq_domain_create_linear(NULL, 1, &irq_ops, NULL);
	if (!domain)
		return -ENOMEM;
	test_irq = irq_create_mapping(domain, 0);
	if (!test_irq)
		return -ENOMEM;

	for (pass = 0; pass < 20; pass++) {
		/* Exercise notifier/PM registration followed by the missing-IRQ unwind. */
		child = new_child(true);
		if (IS_ERR(child))
			return PTR_ERR(child);
		ret = device_is_bound(&child->dev) ? -EINVAL : 0;
		platform_device_unregister(child);
		if (ret)
			return ret;
		psy = power_supply_get_by_name("mtk_charger_type");
		if (psy) {
			power_supply_put(psy);
			return -EINVAL;
		}
		cases++;
		child = new_child(false);
		if (IS_ERR(child))
			return PTR_ERR(child);
		ret = -EINVAL;
		if (!device_is_bound(&child->dev))
			goto remove;
		psy = power_supply_get_by_name("mtk_charger_type");
		if (!psy)
			goto remove;
		msleep(30);
		for (i = 0; i < ARRAY_SIZE(samples); i++) {
			adc_value = samples[i];
			if (power_supply_get_property(psy, POWER_SUPPLY_PROP_VOLTAGE_NOW, &value) ||
			    value.intval != samples[i] * 369 / 39)
				goto put;
			cases++;
		}
		adc_error = -EIO;
		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_VOLTAGE_NOW, &value) != -EIO)
			goto put;
		adc_error = 0;
		adc_value = -1;
		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_VOLTAGE_NOW, &value) != -ERANGE)
			goto put;
		adc_value = INT_MAX;
		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_VOLTAGE_NOW, &value) != -ERANGE)
			goto put;
		cases += 3;
		ret = 0;
put:
		adc_error = 0;
		adc_value = 400;
		power_supply_put(psy);
remove:
		platform_device_unregister(child);
		if (ret)
			return ret;
		psy = power_supply_get_by_name("mtk_charger_type");
		if (psy) {
			power_supply_put(psy);
			return -EINVAL;
		}
		cases++;
		ret = test_active_irq();
		if (ret)
			return ret;
	}
	return 0;
}

static void cleanup(void)
{
	if (test_irq)
		irq_dispose_mapping(test_irq);
	if (domain)
		irq_domain_remove(domain);
	if (!IS_ERR_OR_NULL(charger))
		power_supply_unregister(charger);
	if (mapping_registered)
		iio_map_array_unregister(adc);
	if (adc_registered)
		iio_device_unregister(adc);
	if (adc)
		iio_device_free(adc);
	if (!IS_ERR_OR_NULL(map))
		regmap_exit(map);
	if (!IS_ERR_OR_NULL(parent))
		platform_device_unregister(parent);
}

static int __init fixture_init(void)
{
	struct device_node *root;
	const char *model;
	int ret;

	/* Refuse phones before registering anything that could find a real charger. */
	root = of_find_node_by_path("/");
	ret = !root || of_property_read_string(root, "model", &model) ||
	      strcmp(model, "linux,dummy-virt");
	of_node_put(root);
	if (ret)
		return -ENODEV;
	parent = platform_device_register_simple("recovery-pmic-fixture", -1, NULL, 0);
	if (IS_ERR(parent))
		return PTR_ERR(parent);
	map = regmap_init(&parent->dev, &bus, NULL, &map_config);
	ret = IS_ERR(map) ? PTR_ERR(map) : run_tests();
	cleanup();
	pr_info("CHG-DET cases=%u result=%d\n", cases, ret);
	return ret;
}

static void __exit fixture_exit(void)
{
}

module_init(fixture_init);
module_exit(fixture_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only recovery charger detection provider lifecycle test");
