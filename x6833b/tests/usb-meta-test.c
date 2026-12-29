// SPDX-License-Identifier: GPL-2.0-only
/* Run real vendor callbacks against dummy_hcd, never a physical controller. */
#include <linux/platform_device.h>
#include <linux/module.h>
#include <linux/of.h>

/* Compile the unchanged callbacks into this fixture, without registering them. */
#undef module_platform_driver
#define module_platform_driver(driver)
#include "usb_meta.c"
#undef module_platform_driver

static unsigned int cases, failures;
static int expected = -1;
static bool transport;
static struct platform_device *live_consumer;
static struct device *live_udc;
module_param(cases, uint, 0444);
module_param(failures, uint, 0444);
module_param(expected, int, 0444);
module_param(transport, bool, 0444);

#define CHECK(expr) do { \
	cases++; \
	if (!(expr)) { \
		failures++; \
		pr_err("USB-META FAIL line=%d expr=%s\n", __LINE__, #expr); \
	} \
} while (0)

static void check_clean(void)
{
	unsigned int i;

	CHECK(!_android_dev);
	CHECK(!android_class);
	CHECK(!android_usb_state_monitor_enabled);
	CHECK(!delayed_work_pending(&android_usb_state_monitor_work));
	for (i = 0; supported_functions[i]; i++) {
		CHECK(!supported_functions[i]->initialized);
		CHECK(!supported_functions[i]->config);
		CHECK(!supported_functions[i]->dev);
		CHECK(!supported_functions[i]->dev_name);
	}
}

static struct platform_device *consumer(struct device_node *node)
{
	struct platform_device *pdev;

	pdev = platform_device_alloc("usb-meta-callback-test", PLATFORM_DEVID_NONE);
	if (pdev)
		pdev->dev.of_node = of_node_get(node);
	return pdev;
}

static void put_consumer(struct platform_device *pdev)
{
	if (!pdev)
		return;
	if (platform_get_drvdata(pdev))
		usb_meta_driver.remove(pdev);
	of_node_put(pdev->dev.of_node);
	pdev->dev.of_node = NULL;
	platform_device_put(pdev);
}

static unsigned int configured_functions(void)
{
	struct usb_function *f;
	unsigned int count = 0;

	list_for_each_entry(f, &android_config_driver.functions, list)
		count++;
	return count;
}

static bool wait_configured(struct android_dev *dev)
{
	unsigned int tries;
	unsigned long flags;
	bool ready;

	for (tries = 0; tries < 100; tries++) {
		spin_lock_irqsave(&dev->cdev->lock, flags);
		ready = dev->connected && dev->cdev->config;
		spin_unlock_irqrestore(&dev->cdev->lock, flags);
		if (ready)
			return true;
		msleep(20);
	}
	return false;
}

/* A real ACM composite is the prior owner; never replace it to make META bind. */
static struct usb_function_instance *busy_instance;
static struct usb_function *busy_function;
static struct usb_configuration busy_config = {
	.label = "META ownership regression", .bConfigurationValue = 1,
	.bmAttributes = USB_CONFIG_ATT_ONE, .MaxPower = 100,
};

static int busy_bind_config(struct usb_configuration *config)
{
	return usb_add_function(config, busy_function);
}

static int busy_bind(struct usb_composite_dev *cdev)
{
/* The real composite core can notify any non-configfs gadget too. */
#if IS_ENABLED(CONFIG_ANDROID_USB_CONFIGFS_UEVENT)
	INIT_WORK(&cdev->android_opts.work, android_composite_work);
#endif
	return usb_add_config(cdev, &busy_config, busy_bind_config);
}

static int busy_unbind(struct usb_composite_dev *cdev)
{
#if IS_ENABLED(CONFIG_ANDROID_USB_CONFIGFS_UEVENT)
	cancel_work_sync(&cdev->android_opts.work);
#endif
	return 0;
}

static struct usb_device_descriptor busy_descriptor = {
	.bLength = sizeof(busy_descriptor), .bDescriptorType = USB_DT_DEVICE,
	.bcdUSB = cpu_to_le16(0x0200), .idVendor = cpu_to_le16(0x1d6b),
	.idProduct = cpu_to_le16(0x0104), .bNumConfigurations = 1,
};
static struct usb_string busy_string_defs[] = {
	{ .s = "META prior-owner fixture" }, {},
};
static struct usb_gadget_strings busy_string_table = {
	.language = 0x0409, .strings = busy_string_defs,
};
static struct usb_gadget_strings *busy_strings[] = {
	&busy_string_table, NULL,
};
static struct usb_composite_driver busy_driver = {
	.name = "usb-meta-existing-owner", .dev = &busy_descriptor,
	.strings = busy_strings,
	.bind = busy_bind, .unbind = busy_unbind, .max_speed = USB_SPEED_HIGH,
};

static void ownership_test(struct platform_device *consumer)
{
	int ret;

	busy_instance = usb_get_function_instance("acm");
	if (IS_ERR(busy_instance)) {
		CHECK(false);
		return;
	}
	busy_function = usb_get_function(busy_instance);
	if (IS_ERR(busy_function)) {
		CHECK(false);
		goto instance;
	}
	ret = usb_composite_probe(&busy_driver);
	CHECK(ret == 0);
	if (!ret) {
		CHECK(busy_driver.gadget_driver.is_bound);
		CHECK(usb_meta_driver.probe(consumer) == -EBUSY);
		CHECK(busy_driver.gadget_driver.is_bound);
		check_clean();
		usb_composite_unregister(&busy_driver);
	}
	usb_put_function(busy_function);
instance:
	usb_put_function_instance(busy_instance);
}

static int __init usb_meta_test_init(void)
{
	struct device_node *marker, *valid = NULL, *supplier_node = NULL;
	struct platform_device *pdev = NULL, *other = NULL, *fake = NULL;
	struct device *udc = NULL;
	struct android_dev *dev;
	const char *model;
	unsigned int refs, pass;
	bool attached = false;
	char buf[64];
	int ret = -ENODEV;

	/* All side effects, including supplier lookup, are after this guard. */
	marker = of_find_node_by_path("/usb-meta-fixture");
	if (!marker)
		return -ENODEV;
	of_node_put(marker);
	if (of_property_read_string(of_root, "model", &model) ||
	    strcmp(model, "linux,dummy-virt"))
		return -ENODEV;
	if (expected < 0 || expected > 2 || meta_dt_get_mboot_params() != expected)
		return -EINVAL;

	valid = of_find_node_by_path("/usb-meta-fixture/consumer");
	supplier_node = of_find_node_by_path("/usb-meta-fixture/supplier");
	if (!valid || !supplier_node)
		goto out;
	pdev = consumer(NULL);
	other = consumer(valid);
	if (!pdev || !other) {
		ret = -ENOMEM;
		goto out;
	}

	if (!expected) {
		for (pass = 0; pass < 8; pass++) {
			CHECK(usb_meta_driver.probe(pdev) == 0);
			CHECK(!platform_get_drvdata(pdev));
			usb_meta_driver.remove(pdev);
			check_clean();
		}
		goto done;
	}

	CHECK(usb_meta_driver.probe(pdev) == -EINVAL);
	check_clean();
	CHECK(usb_meta_driver.probe(other) == -EPROBE_DEFER);
	check_clean();
	fake = consumer(supplier_node);
	if (!fake) {
		ret = -ENOMEM;
		goto out;
	}
	ret = platform_device_add(fake);
	if (ret)
		goto out;
	refs = kref_read(&fake->dev.kobj.kref);
	CHECK(usb_meta_driver.probe(other) == -EPROBE_DEFER);
	CHECK(kref_read(&fake->dev.kobj.kref) == refs);
	check_clean();
	/* Ready platform supplier, but no UDC with that name: late error unwind. */
	platform_set_drvdata(fake, fake);
	CHECK(usb_meta_driver.probe(other) == -EBUSY);
	CHECK(kref_read(&fake->dev.kobj.kref) == refs);
	check_clean();
	platform_set_drvdata(fake, NULL);
	platform_device_del(fake);
	put_consumer(fake);
	fake = NULL;

	udc = bus_find_device_by_name(&platform_bus_type, NULL, "dummy_udc.0");
	if (!udc || udc->of_node || !dev_get_drvdata(udc)) {
		ret = -ENODEV;
		goto out;
	}
	/* Temporarily associate this RAM-only provider with our phandle. */
	udc->of_node = of_node_get(supplier_node);
	attached = true;
	refs = kref_read(&udc->kobj.kref);
	ownership_test(other);
	CHECK(kref_read(&udc->kobj.kref) == refs);
	for (pass = 0; pass < 4; pass++) {
		ret = usb_meta_driver.probe(other);
		CHECK(ret == 0);
		if (ret)
			goto out;
		dev = platform_get_drvdata(other);
		CHECK(dev && dev == _android_dev);
		if (!dev || !dev->cdev) {
			ret = -EINVAL;
			goto out;
		}
		CHECK(dev->enabled);
		CHECK(log_show(dev->dev, NULL, buf) == 0);
		CHECK(log_store(dev->dev, NULL, "factory", 7) == 7);
		CHECK(log_show(dev->dev, NULL, buf) == 8);
		CHECK(!memcmp(buf, "factory ", 8));
		CHECK(log_store(dev->dev, NULL, "usb\n", 4) == 4);
		CHECK(log_show(dev->dev, NULL, buf) == 13);
		CHECK(!memcmp(buf, "factory usb\n ", 13));
		CHECK(configured_functions() == (expected == 1 ? 1 : 3));
		CHECK(wait_configured(dev));
		/* Execute the monitor, not only its pending/cancelled state. */
		flush_delayed_work(&android_usb_state_monitor_work);
		CHECK(delayed_work_pending(&android_usb_state_monitor_work));
		CHECK(usb_meta_driver.probe(pdev) == -EBUSY);
		CHECK(platform_get_drvdata(other) == dev);
		CHECK(enable_store(dev->dev, NULL, "invalid", 7) == -EINVAL);
		if (mutex_trylock(&dev->mutex)) {
			CHECK(true);
			mutex_unlock(&dev->mutex);
		} else {
			/* Avoid deadlocking later checks if the original bug returns. */
			CHECK(false);
			ret = -EINVAL;
			goto out;
		}
		CHECK(functions_store(dev->dev, NULL, "acm", 3) == -EBUSY);
		CHECK(enable_store(dev->dev, NULL, "0", 1) == 1);
		CHECK(!dev->enabled && dev->disable_depth == 1);
		CHECK(functions_store(dev->dev, NULL, "acm,acm", 7) == -EEXIST);
		CHECK(list_empty(&dev->enabled_functions));
		CHECK(enable_meta_vcom(expected) == 0);
		CHECK(configured_functions() == (expected == 1 ? 1 : 3));
		CHECK(enable_store(dev->dev, NULL, "0", 1) == 1);
		CHECK(enable_store(dev->dev, NULL, "1", 1) == 1);
		CHECK(configured_functions() == (expected == 1 ? 1 : 3));
		CHECK(state_show(dev->dev, NULL, buf) > 0);
		/* Pending monitor and USB-state work must not survive removal. */
		schedule_work(&dev->work);
		usb_meta_driver.remove(other);
		CHECK(!platform_get_drvdata(other));
		CHECK(kref_read(&udc->kobj.kref) == refs);
		check_clean();
	}
	if (transport) {
		ret = usb_meta_driver.probe(other);
		CHECK(ret == 0);
		if (ret)
			goto out;
		CHECK(wait_configured(platform_get_drvdata(other)));
		live_consumer = other;
		other = NULL;
		live_udc = udc;
		udc = NULL;
		attached = false;
	}
done:
	pr_info("USB-META cases=%u failures=%u mode=%d\n", cases, failures, expected);
	ret = failures ? -EINVAL : 0;
out:
	put_consumer(other);
	put_consumer(pdev);
	if (fake) {
		platform_set_drvdata(fake, NULL);
		if (device_is_registered(&fake->dev))
			platform_device_del(fake);
		put_consumer(fake);
	}
	if (attached) {
		of_node_put(udc->of_node);
		udc->of_node = NULL;
	}
	put_device(udc);
	of_node_put(valid);
	of_node_put(supplier_node);
	return ret;
}

static void __exit usb_meta_test_exit(void)
{
	if (live_consumer) {
		put_consumer(live_consumer);
		live_consumer = NULL;
		of_node_put(live_udc->of_node);
		live_udc->of_node = NULL;
		put_device(live_udc);
		live_udc = NULL;
	}
}
module_init(usb_meta_test_init);
module_exit(usb_meta_test_exit);
