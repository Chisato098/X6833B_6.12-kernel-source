// SPDX-License-Identifier: GPL-2.0-only
/* Synthetic I2C/GPIO/RAM provider. Never attaches to a phone or a physical bus. */
#include <linux/gpio/driver.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>

static struct i2c_adapter adapter;
static struct i2c_client *client, *occupied;
static struct device_node *gpio_node;
static struct gpio_chip gpio;
static struct irq_domain *domain;
static unsigned int test_irq;
static DEFINE_MUTEX(control);
static u8 registers[256], ram[65536];
static unsigned int ram_address, scenario, transactions, ram_writes;
static unsigned int original_address;
static unsigned int irq_reads, fault, ram_faults;
static int gpio_level;
static bool ready;

static int transfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int count)
{
	u8 reg;
	unsigned int i;

	transactions++;
	if (!gpio_level) /* Reset held low: the stock part does not ACK. */
		return -EREMOTEIO;
	if (scenario == 5 || ((scenario == 9 || scenario == 10) && msgs[0].addr == 0x5a))
		return -EREMOTEIO;
	if (count == 2 && msgs[0].len == 1 && (msgs[1].flags & I2C_M_RD)) {
		if (scenario == 6)
			return 1; /* Genuine short I2C transfer, not a successful read. */
		reg = msgs[0].buf[0];
		if (reg == 0x42 && fault == 1) {
			ram_faults++;
			return -EREMOTEIO;
		}
		if (reg == 0x02)
			irq_reads++;
		if (reg == 0x52)
			registers[reg] &= ~1; /* RAM model: diagnostic command completes. */
		for (i = 0; i < msgs[1].len; ++i)
			msgs[1].buf[i] = reg == 0x42 ? ram[ram_address++ & 65535] : registers[(reg+i) & 255];
		return 2;
	}
	if (count != 1 || !msgs[0].len || (msgs[0].flags & I2C_M_RD))
		return -EOPNOTSUPP;
	if (scenario == 7)
		return 0; /* Short write must fail the software-reset probe gate. */
	reg = msgs[0].buf[0];
	if (reg == 0x42 && fault == 2) {
		ram_faults++;
		return -EREMOTEIO;
	}
	for (i = 1; i < msgs[0].len; ++i) {
		if (reg == 0x42) {
			ram[ram_address++ & 65535] = msgs[0].buf[i];
			ram_writes++;
		} else if (reg) { /* Software reset must not overwrite read-only chip ID. */
			registers[(reg+i-1) & 255] = msgs[0].buf[i];
		}
	}
	if (reg == 0x40 || reg == 0x41)
		ram_address = registers[0x40] * 256 + registers[0x41];
	return 1;
}

static u32 functionality(struct i2c_adapter *adap)
{
	return scenario == 11 ? 0 : I2C_FUNC_I2C | I2C_FUNC_SMBUS_BYTE_DATA;
}

static const struct i2c_algorithm algorithm = {
	.master_xfer = transfer, .functionality = functionality,
};

static int gpio_get(struct gpio_chip *chip, unsigned int offset)
{
	return gpio_level;
}

static void gpio_set(struct gpio_chip *chip, unsigned int offset, int value)
{
	gpio_level = value;
}

static int gpio_output(struct gpio_chip *chip, unsigned int offset, int value)
{
	gpio_set(chip, offset, value);
	return 0;
}

static int gpio_input(struct gpio_chip *chip, unsigned int offset)
{
	return 0;
}

static int gpio_irq(struct gpio_chip *chip, unsigned int offset)
{
	return scenario == 14 ? -ENXIO : test_irq;
}

static void mask_irq(struct irq_data *data) { }
static void unmask_irq(struct irq_data *data) { }
static int set_irq_type(struct irq_data *data, unsigned int type)
{
	return type == IRQ_TYPE_EDGE_FALLING ? 0 : -EINVAL;
}

/* Consumer must use ONESHOT with its threaded handler. */
static struct irq_chip chip = {
	.name = "haptic-ram-fixture", .irq_mask = mask_irq, .irq_unmask = unmask_irq,
	.irq_set_type = set_irq_type,
};

static int map_irq(struct irq_domain *d, unsigned int irq, irq_hw_number_t hw)
{
	irq_set_chip_and_handler(irq, &chip, handle_simple_irq);
	irq_set_noprobe(irq);
	return 0;
}

static const struct irq_domain_ops irq_ops = { .map = map_irq };

static int trigger(const char *value, const struct kernel_param *param)
{
	unsigned int next;
	int ret;

	if (kstrtouint(value, 0, &next) || next != 1)
		return -EINVAL;
	mutex_lock(&control);
	if (!ready || !client || !client->dev.driver || scenario != 13)
		ret = -ENODEV;
	else {
		ret = generic_handle_irq_safe(test_irq);
		synchronize_irq(test_irq);
	}
	mutex_unlock(&control);
	return ret;
}

static const struct kernel_param_ops trigger_ops = { .set = trigger };
module_param_cb(trigger, &trigger_ops, NULL, 0200);

static void delete_client(void)
{
	if (client) {
		i2c_unregister_device(client);
		client = NULL;
	}
	if (occupied) {
		i2c_unregister_device(occupied);
		occupied = NULL;
	}
}

static int select_case(const char *value, const struct kernel_param *param)
{
	struct i2c_board_info info = { I2C_BOARD_INFO("haptic_nv", 0x5a) };
	const char *node = "/haptic-test-valid";
	unsigned int next;
	int ret;

	ret = kstrtouint(value, 0, &next);
	if (ret || next > 17)
		return -EINVAL;
	mutex_lock(&control);
	if (!ready) {
		ret = -ENODEV;
		goto out;
	}
	delete_client();
	scenario = next;
	fault = 0;
	if (!next)
		goto out;
	memset(registers, 0, sizeof(registers));
	memset(ram, 0, sizeof(ram));
	ram_address = 0;
	registers[0] = next == 4 ? 0xff : 0;
	registers[0x64] = next == 8 ? 0 : 0x80;
	if (next == 2)
		node = "/haptic-test-missing-gpio";
	if (next == 3)
		node = "/haptic-test-missing-calibration";
	if (next == 9 || next == 10)
		node = "/haptic-test-alternate";
	if (next == 13 || next == 14)
		node = "/haptic-test-irq";
	if (next == 15)
		node = "/haptic-test-deferred-gpio";
	if (next == 16)
		node = "/haptic-test-invalid-duration";
	if (next == 17)
		node = "/haptic-test-invalid-address";
	if (next == 9) {
		occupied = i2c_new_dummy_device(&adapter, 0x5b);
		if (IS_ERR(occupied)) {
			ret = PTR_ERR(occupied);
			occupied = NULL;
			goto out;
		}
	}
	if (next != 12) {
		info.of_node = of_find_node_by_path(node);
		if (!info.of_node) {
			ret = -ENOENT;
			goto out;
		}
	}
	client = i2c_new_client_device(&adapter, &info);
	of_node_put(info.of_node);
	if (IS_ERR(client)) {
		ret = PTR_ERR(client);
		client = NULL;
	} else
		original_address = client->addr;
out:
	mutex_unlock(&control);
	return ret;
}

static int get_bound(char *buffer, const struct kernel_param *param)
{
	int bound;

	mutex_lock(&control);
	bound = client && client->dev.driver;
	mutex_unlock(&control);
	return sysfs_emit(buffer, "%d\n", bound);
}

static const struct kernel_param_ops scenario_ops = { .set = select_case, .get = param_get_uint };
static const struct kernel_param_ops bound_ops = { .get = get_bound };
module_param_cb(scenario, &scenario_ops, &scenario, 0600);
module_param_cb(bound, &bound_ops, NULL, 0400);
module_param(transactions, uint, 0400);
module_param(ram_writes, uint, 0400);
module_param(original_address, uint, 0400);
module_param(irq_reads, uint, 0400);
module_param(fault, uint, 0600);
module_param(ram_faults, uint, 0400);

static int __init fixture_init(void)
{
	struct device_node *root;
	const char *model;
	int ret;

	root = of_find_node_by_path("/");
	ret = !root || of_property_read_string(root, "model", &model) ||
	      strcmp(model, "linux,dummy-virt");
	of_node_put(root);
	if (ret)
		return -ENODEV;
	gpio_node = of_find_node_by_path("/haptic-test-gpio");
	if (!gpio_node)
		return -ENODEV;
	gpio.label = "haptic-test-gpio";
	gpio.owner = THIS_MODULE;
	gpio.base = -1;
	gpio.ngpio = 2;
	gpio.fwnode = of_fwnode_handle(gpio_node);
	gpio.get = gpio_get;
	gpio.set = gpio_set;
	gpio.direction_output = gpio_output;
	gpio.direction_input = gpio_input;
	gpio.to_irq = gpio_irq;
	ret = gpiochip_add_data(&gpio, NULL);
	if (ret)
		goto put_node;
	strscpy(adapter.name, "QEMU RAM haptic fixture", sizeof(adapter.name));
	adapter.owner = THIS_MODULE;
	adapter.algo = &algorithm;
	ret = i2c_add_adapter(&adapter);
	if (ret)
		goto remove_gpio;
	domain = irq_domain_add_linear(NULL, 1, &irq_ops, NULL);
	if (!domain) {
		ret = -ENOMEM;
		goto remove_adapter;
	}
	test_irq = irq_create_mapping(domain, 0);
	if (!test_irq) {
		ret = -ENOMEM;
		goto remove_domain;
	}
	ready = true;
	return 0;
remove_domain:
	irq_domain_remove(domain);
remove_adapter:
	i2c_del_adapter(&adapter);
remove_gpio:
	gpiochip_remove(&gpio);
put_node:
	of_node_put(gpio_node);
	return ret;
}

static void __exit fixture_exit(void)
{
	mutex_lock(&control);
	ready = false;
	delete_client();
	irq_dispose_mapping(test_irq);
	irq_domain_remove(domain);
	i2c_del_adapter(&adapter);
	gpiochip_remove(&gpio);
	of_node_put(gpio_node);
	mutex_unlock(&control);
}
module_init(fixture_init);
module_exit(fixture_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QEMU-only AW862xx I2C/GPIO/firmware lifecycle fixture");
