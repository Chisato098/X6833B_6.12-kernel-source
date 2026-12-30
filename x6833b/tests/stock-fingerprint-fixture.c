// SPDX-License-Identifier: GPL-2.0-only
/* RAM SPI/regulator/GPIO/IRQ suppliers for the actual external fingerprint .ko.
 * Before any registration this refuses real hardware or an unmarked DT.
 */
#include <linux/gpio/driver.h>
#include <linux/gpio/machine.h>
#include <linux/interrupt.h>
#include <linux/input.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/machine.h>
#include <linux/spi/spi.h>
#include <linux/slab.h>
#include "mtk_disp_notify.h"

static DEFINE_MUTEX(control);
static struct platform_device *parent;
static struct spi_controller *controller;
static struct spi_device *sensor;
static struct regulator_dev *regulator;
static struct irq_domain *domain;
static struct gpio_chip gpio;
static unsigned int irq, scenario, transactions, power_on, power_off, failures, reset_changes;
static unsigned int gpio_values = 1, directions;
static unsigned int key_events, last_key, key_presses, key_releases;
static int transfer_error, power_error, reset_error, wake_error;
static bool ready, masked = true, rail_enabled, lookup_registered, input_registered;
module_param(transactions, uint, 0444);
module_param(power_on, uint, 0444);
module_param(power_off, uint, 0444);
module_param(failures, uint, 0444);
module_param(reset_changes, uint, 0444);
module_param(transfer_error, int, 0644);
module_param(power_error, int, 0644);
module_param(reset_error, int, 0644);
module_param(wake_error, int, 0644);
module_param(key_events, uint, 0444);
module_param(last_key, uint, 0444);
module_param(key_presses, uint, 0444);
module_param(key_releases, uint, 0444);

static void key_event(struct input_handle *handle, unsigned int type, unsigned int code, int value)
{
	if (type == EV_KEY) {
		key_events++; last_key = code;
		if (value == 1) key_presses++;
		if (value == 0) key_releases++;
	}
}
static int key_connect(struct input_handler *handler, struct input_dev *dev, const struct input_device_id *id)
{
	struct input_handle *handle;
	int ret;
	if (!dev->name || strcmp(dev->name, "tran_fp_input")) return -ENODEV;
	handle = kzalloc(sizeof(*handle), GFP_KERNEL); if (!handle) return -ENOMEM;
	handle->dev = dev; handle->handler = handler; handle->name = "fp-ram-input-observer";
	ret = input_register_handle(handle); if (ret) goto free;
	ret = input_open_device(handle); if (!ret) return 0;
	input_unregister_handle(handle);
free:
	kfree(handle); return ret;
}
static void key_disconnect(struct input_handle *handle)
{
	input_close_device(handle); input_unregister_handle(handle); kfree(handle);
}
static const struct input_device_id key_ids[] = { { .driver_info = 1 }, { } };
static struct input_handler key_handler = { .event = key_event, .connect = key_connect,
	.disconnect = key_disconnect, .name = "fp-ram-input-observer", .id_table = key_ids };

static struct regulator_consumer_supply supplies[] = {
	{ .supply = "vmch", .dev_name = "spi-fp-ram-goodix" },
	{ .supply = "vmch", .dev_name = "spi-fp-ram-chipone" },
	{ .supply = "vmch", .dev_name = "spi-fp-ram-silead" },
};
static struct regulator_init_data regulator_init = {
	.constraints = { .name = "fp-ram-fixed", .min_uV = 3300000, .max_uV = 3300000,
		.valid_ops_mask = REGULATOR_CHANGE_STATUS },
	.num_consumer_supplies = ARRAY_SIZE(supplies), .consumer_supplies = supplies,
};
static int regulator_on(struct regulator_dev *dev) { if (power_error) return power_error; power_on++; rail_enabled = true; return 0; }
static int regulator_off(struct regulator_dev *dev) { power_off++; rail_enabled = false; return 0; }
static int regulator_enabled(struct regulator_dev *dev) { return rail_enabled; }
static int regulator_voltage(struct regulator_dev *dev) { return 3300000; }
static const struct regulator_ops regulator_ops = { .enable = regulator_on, .disable = regulator_off,
	.get_voltage = regulator_voltage, .is_enabled = regulator_enabled };
static const struct regulator_desc regulator_desc = { .name = "fp-ram-fixed", .owner = THIS_MODULE,
	.type = REGULATOR_VOLTAGE, .ops = &regulator_ops, .n_voltages = 1, .fixed_uV = 3300000 };
static int gpio_get(struct gpio_chip *chip, unsigned int offset) { return !!(gpio_values & BIT(offset)); }
static void gpio_set(struct gpio_chip *chip, unsigned int offset, int value)
{ if (value) gpio_values |= BIT(offset); else gpio_values &= ~BIT(offset); reset_changes++; }
static int gpio_direction(struct gpio_chip *chip, unsigned int offset) { return !!(directions & BIT(offset)); }
static int gpio_input(struct gpio_chip *chip, unsigned int offset) { directions |= BIT(offset); return 0; }
static int gpio_output(struct gpio_chip *chip, unsigned int offset, int value)
{ if (reset_error) return reset_error; directions &= ~BIT(offset); gpio_set(chip, offset, value); return 0; }
static int gpio_irq(struct gpio_chip *chip, unsigned int offset) { return offset == 1 ? irq : -EINVAL; }
static void irq_mask(struct irq_data *data) { masked = true; }
static void irq_unmask(struct irq_data *data) { masked = false; }
static int irq_type(struct irq_data *data, unsigned int type) { return type == IRQ_TYPE_EDGE_RISING ? 0 : -EINVAL; }
static int irq_wake(struct irq_data *data, unsigned int enabled) { return wake_error; }
static struct irq_chip irq_chip = { .name = "fp-ram-irq", .irq_mask = irq_mask,
	.irq_unmask = irq_unmask, .irq_set_type = irq_type, .irq_set_wake = irq_wake };
static int irq_map(struct irq_domain *d, unsigned int virtual, irq_hw_number_t hardware)
{ irq_set_chip_and_handler(virtual, &irq_chip, handle_simple_irq); irq_set_noprobe(virtual); return 0; }
static const struct irq_domain_ops irq_ops = { .map = irq_map, .xlate = irq_domain_xlate_onecell };
static struct gpiod_lookup_table lookup = { .table = {
	GPIO_LOOKUP("fp-ram-gpio", 0, "reset", GPIO_ACTIVE_LOW),
	GPIO_LOOKUP("fp-ram-gpio", 1, "irq", GPIO_ACTIVE_HIGH), { } } };
static const struct property_entry goodix_properties[] = { PROPERTY_ENTRY_BOOL("transsion,experimental-port"),
	PROPERTY_ENTRY_U32("transsion,fp-vdd-microvolt", 3300000), PROPERTY_ENTRY_BOOL("goodix"), { } };
static const struct property_entry chipone_properties[] = { PROPERTY_ENTRY_BOOL("transsion,experimental-port"),
	PROPERTY_ENTRY_U32("transsion,fp-vdd-microvolt", 3300000), PROPERTY_ENTRY_BOOL("chipone"), { } };
static const struct property_entry silead_properties[] = { PROPERTY_ENTRY_BOOL("transsion,experimental-port"),
	PROPERTY_ENTRY_U32("transsion,fp-vdd-microvolt", 3300000), PROPERTY_ENTRY_BOOL("silead"), { } };
static const struct software_node nodes[] = { { .name = "fp-ram-goodix", .properties = goodix_properties },
	{ .name = "fp-ram-chipone", .properties = chipone_properties },
	{ .name = "fp-ram-silead", .properties = silead_properties } };

static int spi_transfer(struct spi_controller *ctl, struct spi_message *message)
{
	struct spi_transfer *transfer;
	u8 id[4];
	message->status = 0;
	list_for_each_entry(transfer, &message->transfers, transfer_list) {
		const u8 *tx = transfer->tx_buf;
		u8 *rx = transfer->rx_buf;
		unsigned int call = transactions++;
		if (transfer_error) { message->status = transfer_error; break; }
		if (!tx || !rx || transfer->speed_hz != 1000000 || transfer->len > 7) {
			failures++; message->status = -EINVAL; break;
		}
		memset(rx, 0, transfer->len);
		if (scenario == 1) {
			if (call % 2 == 0 && transfer->len == 3 && tx[0] == 0xf0) { }
			else if (call % 2 == 1 && transfer->len == 5 && tx[0] == 0xf1) {
				id[0] = 5; id[1] = 2; id[2] = 2; id[3] = 1; memcpy(rx + 1, id, 4);
			} else { failures++; message->status = -EPROTO; break; }
		} else if (scenario == 2) {
			if (call % 2 == 0 && transfer->len == 6 && tx[0] == 8 && tx[1] == 0x55) { }
			else if (call % 2 == 1 && transfer->len == 7 && tx[0] == 0) { rx[1] = 0x73; rx[2] = 0x16; }
			else { failures++; message->status = -EPROTO; break; }
		} else if (scenario == 3) {
			if (transfer->len == 7 && tx[0] == 0xfc) { rx[3] = 0x57; rx[4] = 0x61; }
			else { failures++; message->status = -EPROTO; break; }
		}
		message->actual_length += transfer->len;
	}
	spi_finalize_current_message(ctl);
	return 0;
}
static int select_case(const char *value, const struct kernel_param *parameter)
{
	struct spi_board_info info = { .modalias = "tran_fp", .max_speed_hz = 4000000, .chip_select = 0 };
	unsigned int next;
	int ret = kstrtouint(value, 0, &next);
	if (ret || next > 4) return -EINVAL;
	mutex_lock(&control);
	if (!ready) { ret = -ENODEV; goto out; }
	if (sensor) { spi_unregister_device(sensor); sensor = NULL; }
	scenario = next; transactions = 0;
	if (next) {
		info.swnode = &nodes[next == 4 ? 0 : next - 1];
		gpiod_remove_lookup_table(&lookup);
		lookup.dev_id = supplies[next == 4 ? 0 : next - 1].dev_name;
		gpiod_add_lookup_table(&lookup);
		sensor = spi_new_device(controller, &info);
		if (!sensor) ret = -ENOMEM;
	}
out:
	mutex_unlock(&control); return ret;
}
static int get_bound(char *buffer, const struct kernel_param *parameter)
{
	int result;
	mutex_lock(&control); result = sysfs_emit(buffer, "%u\n", sensor && sensor->dev.driver);
	mutex_unlock(&control); return result;
}
static int fire_irq(const char *value, const struct kernel_param *parameter)
{
	int ret;
	mutex_lock(&control);
	ret = !ready || !sensor ? -ENODEV :
		(masked || irqd_irq_disabled(irq_get_irq_data(irq))) ? -EAGAIN : generic_handle_irq_safe(irq);
	if (!ret) synchronize_irq(irq);
	mutex_unlock(&control); return ret;
}
static int display_event(const char *value, const struct kernel_param *parameter)
{
	unsigned int screen;
	int ret = kstrtouint(value, 0, &screen), blank;
	if (ret || screen > 1) return -EINVAL;
	mutex_lock(&control);
	if (!ready || !sensor || !sensor->dev.driver) ret = -ENODEV;
	else {
		blank = screen ? MTK_DISP_BLANK_UNBLANK : MTK_DISP_BLANK_POWERDOWN;
		ret = notifier_to_errno(mtk_disp_notifier_call_chain(MTK_DISP_EVENT_BLANK, &blank));
	}
	mutex_unlock(&control); return ret;
}
static const struct kernel_param_ops scenario_ops = { .get = param_get_uint, .set = select_case };
static const struct kernel_param_ops bound_ops = { .get = get_bound };
static const struct kernel_param_ops fire_ops = { .set = fire_irq };
static const struct kernel_param_ops display_ops = { .set = display_event };
module_param_cb(scenario, &scenario_ops, &scenario, 0600);
module_param_cb(bound, &bound_ops, NULL, 0400);
module_param_cb(fire, &fire_ops, NULL, 0200);
module_param_cb(display, &display_ops, NULL, 0200);

static void cleanup(void)
{
	if (sensor) spi_unregister_device(sensor);
	if (input_registered) input_unregister_handler(&key_handler);
	if (controller) spi_unregister_controller(controller);
	if (regulator) regulator_unregister(regulator);
	if (lookup_registered) gpiod_remove_lookup_table(&lookup);
	if (gpio.parent) gpiochip_remove(&gpio);
	if (irq) irq_dispose_mapping(irq);
	if (domain) irq_domain_remove(domain);
	if (parent) { pm_runtime_disable(&parent->dev); platform_device_unregister(parent); }
}
static int __init fixture_init(void)
{
	struct regulator_config config = { .init_data = &regulator_init };
	struct device_node *marker;
	const char *model;
	int ret;
	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt")) return -EPERM;
	marker = of_find_node_by_path("/remaining17-fixture"); if (!marker) return -EPERM;
	of_node_put(marker);
	parent = platform_device_register_simple("fp-ram-suppliers", PLATFORM_DEVID_NONE, NULL, 0);
	if (IS_ERR(parent)) { ret = PTR_ERR(parent); parent = NULL; return ret; }
	pm_runtime_no_callbacks(&parent->dev); pm_runtime_set_active(&parent->dev); pm_runtime_enable(&parent->dev);
	domain = irq_domain_create_linear(NULL, 1, &irq_ops, NULL);
	if (!domain) { ret = -ENOMEM; goto fail; }
	irq = irq_create_mapping(domain, 0); if (!irq) { ret = -ENOMEM; goto fail; }
	gpio = (struct gpio_chip){ .label = "fp-ram-gpio", .owner = THIS_MODULE, .base = -1, .ngpio = 2,
		.parent = &parent->dev, .get = gpio_get, .set = gpio_set, .get_direction = gpio_direction,
		.direction_input = gpio_input, .direction_output = gpio_output, .to_irq = gpio_irq, .can_sleep = true };
	ret = gpiochip_add_data(&gpio, NULL); if (ret) { gpio.parent = NULL; goto fail; }
	controller = spi_alloc_host(&parent->dev, 0); if (!controller) { ret = -ENOMEM; goto fail; }
	controller->bus_num = -1; controller->num_chipselect = 1; controller->mode_bits = SPI_MODE_0;
	controller->bits_per_word_mask = SPI_BPW_MASK(8); controller->transfer_one_message = spi_transfer;
	ret = spi_register_controller(controller);
	if (ret) { spi_controller_put(controller); controller = NULL; goto fail; }
	lookup.dev_id = supplies[0].dev_name; gpiod_add_lookup_table(&lookup); lookup_registered = true;
	config.dev = &parent->dev;
	regulator = regulator_register(&parent->dev, &regulator_desc, &config);
	if (IS_ERR(regulator)) { ret = PTR_ERR(regulator); regulator = NULL; goto fail; }
	ret = input_register_handler(&key_handler); if (ret) goto fail;
	input_registered = true;
	ready = true;
	return 0;
fail:
	cleanup(); return ret;
}
static void __exit fixture_exit(void)
{
	mutex_lock(&control); ready = false; cleanup(); mutex_unlock(&control);
}
module_init(fixture_init);
module_exit(fixture_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Guarded RAM-only suppliers for actual V908 fingerprint probe, IOCTL, events and withdrawal");
