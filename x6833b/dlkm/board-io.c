// SPDX-License-Identifier: GPL-2.0-only
/* QEMU only: emulate the three PN553 GPIOs and one fixed regulator enable. */
#include <linux/gpio/driver.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

struct board_io {
	struct gpio_chip gpio;
	struct i2c_adapter bus;
	unsigned long pins;
	int irq;
};

static int lab_get(struct gpio_chip *gc, unsigned int pin)
{
	struct board_io *io = gpiochip_get_data(gc);

	return test_bit(pin, &io->pins);
}

static void lab_set(struct gpio_chip *gc, unsigned int pin, int val)
{
	struct board_io *io = gpiochip_get_data(gc);

	assign_bit(pin, &io->pins, val);
}

static int lab_input(struct gpio_chip *gc, unsigned int pin)
{
	return pin == 1 ? 0 : -EINVAL;
}

static int lab_output(struct gpio_chip *gc, unsigned int pin, int val)
{
	if (pin != 5 && pin != 10 && pin != 44)
		return -EINVAL;
	lab_set(gc, pin, val);
	return 0;
}

static int lab_irq(struct gpio_chip *gc, unsigned int pin)
{
	struct board_io *io = gpiochip_get_data(gc);

	return pin == 1 ? io->irq : -EINVAL;
}

static int lab_xfer(struct i2c_adapter *bus, struct i2c_msg *msg, int num)
{
	struct board_io *io = i2c_get_adapdata(bus);
	static const u8 request[] = { 0x20, 0x00, 0x01, 0x00 };
	static const u8 reply[] = { 0x40, 0x00, 0x01, 0x00 };

	if (num != 1 || msg->addr != 0x28 || !lab_get(&io->gpio, 44) ||
	    lab_get(&io->gpio, 10))
		return -ENXIO;
	if (msg->flags & I2C_M_RD) {
		if (msg->len != sizeof(reply) || !lab_get(&io->gpio, 1))
			return -EINVAL;
		memcpy(msg->buf, reply, sizeof(reply));
		lab_set(&io->gpio, 1, 0);
	} else {
		if (msg->len != sizeof(request) || memcmp(msg->buf, request, sizeof(request)))
			return -EINVAL;
		lab_set(&io->gpio, 1, 1);
	}
	return 1;
}

static u32 lab_caps(struct i2c_adapter *bus)
{
	return I2C_FUNC_I2C;
}

static const struct i2c_algorithm lab_algo = {
	.master_xfer = lab_xfer,
	.functionality = lab_caps,
};

static int lab_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct board_io *io;
	int ret;

	io = devm_kzalloc(dev, sizeof(*io), GFP_KERNEL);
	if (!io)
		return -ENOMEM;
	io->irq = platform_get_irq(pdev, 0);
	if (io->irq < 0)
		return io->irq;
	io->gpio = (struct gpio_chip) {
		.label = "x6833b-lab", .parent = dev, .owner = THIS_MODULE,
		.base = -1, .ngpio = 45, .get = lab_get, .set = lab_set,
		.direction_input = lab_input, .direction_output = lab_output,
		.to_irq = lab_irq,
	};
	ret = devm_gpiochip_add_data(dev, &io->gpio, io);
	if (ret)
		return ret;
	io->bus.owner = THIS_MODULE;
	io->bus.algo = &lab_algo;
	io->bus.dev.parent = dev;
	io->bus.dev.of_node = dev->of_node;
	strscpy(io->bus.name, "x6833b-lab");
	i2c_set_adapdata(&io->bus, io);
	platform_set_drvdata(pdev, io);
	return i2c_add_adapter(&io->bus);
}

static void lab_remove(struct platform_device *pdev)
{
	struct board_io *io = platform_get_drvdata(pdev);

	i2c_del_adapter(&io->bus);
}

static const struct of_device_id lab_ids[] = {
	{ .compatible = "x6833b,virt-board-io" }, {}
};

static struct platform_driver lab_driver = {
	.driver = { .name = "x6833b-lab", .of_match_table = lab_ids },
	.probe = lab_probe,
	.remove = lab_remove,
};
module_platform_driver(lab_driver);
MODULE_LICENSE("GPL");
