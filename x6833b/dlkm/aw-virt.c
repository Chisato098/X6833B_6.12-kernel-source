// SPDX-License-Identifier: GPL-2.0-only
/* QEMU only: observe the production AW8622X driver's I2C transactions. */
#include <linux/gpio/driver.h>
#include <linux/i2c.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

struct model {
	struct gpio_chip gpio;
	struct i2c_adapter bus;
	struct irq_domain *domain;
	int irq;
	bool reset;
	u8 regs[256], ram[4096];
	unsigned int addr;
};

static void mask_pin(struct irq_data *data) {}

static int edge_type(struct irq_data *data, unsigned int type)
{
	return type == IRQ_TYPE_EDGE_FALLING ? 0 : -EINVAL;
}

/* The virt GIC cannot act as a falling-edge GPIO controller. */
static struct irq_chip pin_chip = {
	.name = "aw-virt", .irq_mask = mask_pin, .irq_unmask = mask_pin,
	.irq_set_type = edge_type,
};

static int map_pin(struct irq_domain *domain, unsigned int irq, irq_hw_number_t hw)
{
	irq_set_chip_and_handler(irq, &pin_chip, handle_simple_irq);
	irq_set_noprobe(irq);
	return 0;
}

static const struct irq_domain_ops pin_ops = { .map = map_pin };

static void free_pin(void *data)
{
	struct model *m = data;

	if (m->irq)
		irq_dispose_mapping(m->irq);
	irq_domain_remove(m->domain);
}

static int get_pin(struct gpio_chip *gc, unsigned int n)
{
	struct model *m = gpiochip_get_data(gc);

	return n == 159 ? m->reset : 1;
}

static void set_pin(struct gpio_chip *gc, unsigned int n, int value)
{
	struct model *m = gpiochip_get_data(gc);

	if (n == 159)
		m->reset = value;
}

static int output(struct gpio_chip *gc, unsigned int n, int value)
{
	if (n != 159)
		return -EINVAL;
	set_pin(gc, n, value);
	return 0;
}

static int input(struct gpio_chip *gc, unsigned int n)
{
	return n == 14 ? 0 : -EINVAL;
}

static int irq_for_pin(struct gpio_chip *gc, unsigned int n)
{
	struct model *m = gpiochip_get_data(gc);

	return n == 14 ? m->irq : -EINVAL;
}

static int transfer(struct i2c_adapter *bus, struct i2c_msg *msg, int count)
{
	struct model *m = i2c_get_adapdata(bus);
	bool read = count == 2;
	unsigned int reg, len;
	u8 *buf, *ptr;

	if (!m->reset || msg->addr != 0x58 || !msg->len || msg->flags & I2C_M_RD ||
	    (count != 1 && !read) || (read && (msg->len != 1 || msg[1].addr != 0x58 ||
					       !(msg[1].flags & I2C_M_RD))))
		return -ENXIO;
	reg = msg->buf[0];
	len = read ? msg[1].len : msg->len - 1;
	buf = read ? msg[1].buf : msg->buf + 1;
	if (reg == 0x42) {
		if (m->addr < 0x800 || m->addr + len > sizeof(m->ram))
			return -EINVAL;
		ptr = m->ram + m->addr;
		m->addr += len;
	} else {
		if (reg + len > sizeof(m->regs))
			return -EINVAL;
		ptr = m->regs + reg;
	}
	if (read) {
		memcpy(buf, ptr, len);
		return count;
	}
	memcpy(ptr, buf, len);
	if (reg == 0x52)
		m->regs[0x52] &= ~BIT(0); /* offset calibration finished */
	if (reg == 0 && len == 1 && buf[0] == 0xaa) {
		m->regs[0] = 0;
		m->regs[7] = 0x80;
		m->regs[0x55] = 180;
	}
	if (reg == 0x40 && len == 2)
		m->addr = (buf[0] << 8) | buf[1];
	if (reg == 9 && len == 1) {
		if (buf[0] == 1)
			pr_info("AW-GO: seq=%u loop=%u gain=%u\n", m->regs[10],
				m->regs[18] >> 4, m->regs[7]);
		else if (buf[0] == 2)
			pr_info("AW-STOP\n");
	}
	return count;
}

static u32 functionality(struct i2c_adapter *bus)
{
	return I2C_FUNC_I2C | I2C_FUNC_SMBUS_EMUL;
}

static const struct i2c_algorithm algorithm = {
	.master_xfer = transfer, .functionality = functionality,
};

static int probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct model *m;
	int ret;

	if (!of_device_is_compatible(of_root, "linux,dummy-virt"))
		return -ENODEV;
	m = devm_kzalloc(dev, sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;
	m->domain = irq_domain_create_linear(NULL, 1, &pin_ops, NULL);
	if (!m->domain)
		return -ENOMEM;
	ret = devm_add_action_or_reset(dev, free_pin, m);
	if (ret)
		return ret;
	m->irq = irq_create_mapping(m->domain, 0);
	if (!m->irq)
		return -ENOMEM;
	m->gpio = (struct gpio_chip) {
		.label = "aw-virt", .parent = dev, .owner = THIS_MODULE,
		.base = -1, .ngpio = 160, .get = get_pin, .set = set_pin,
		.direction_input = input, .direction_output = output, .to_irq = irq_for_pin,
	};
	ret = devm_gpiochip_add_data(dev, &m->gpio, m);
	if (ret)
		return ret;
	m->regs[0x64] = 0x80;
	m->bus.owner = THIS_MODULE;
	m->bus.algo = &algorithm;
	m->bus.dev.parent = dev;
	m->bus.dev.of_node = dev->of_node;
	strscpy(m->bus.name, "aw-virt");
	i2c_set_adapdata(&m->bus, m);
	platform_set_drvdata(pdev, m);
	return i2c_add_adapter(&m->bus);
}

static void remove_bus(struct platform_device *pdev)
{
	struct model *m = platform_get_drvdata(pdev);

	i2c_del_adapter(&m->bus);
}

static const struct of_device_id match[] = { { .compatible = "x6833b,aw-virt" }, {} };
static struct platform_driver aw_virt = {
	.probe = probe,
	.remove = remove_bus,
	.driver = { .name = "aw-virt", .of_match_table = match },
};
module_platform_driver(aw_virt);
MODULE_LICENSE("GPL");
