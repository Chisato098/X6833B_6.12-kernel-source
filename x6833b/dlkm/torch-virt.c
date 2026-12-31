// SPDX-License-Identifier: GPL-2.0-only
/* AW36515 bus and GPIO157 state observer. Only for the diskless virt guest. */
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pinctrl/machine.h>
#include <linux/pinctrl/pinconf.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/platform_device.h>

static unsigned int hwen, enable, timing, main_level, sub_level, errors;
static bool nack;
module_param(hwen, uint, 0444);
module_param(enable, uint, 0444);
module_param(timing, uint, 0444);
module_param(main_level, uint, 0444);
module_param(sub_level, uint, 0444);
module_param(errors, uint, 0444);
module_param(nack, bool, 0600);

static int groups(struct pinctrl_dev *pc)
{
	return 0;
}

static const char *group_name(struct pinctrl_dev *pc, unsigned int selector)
{
	return NULL;
}

static int map_node(struct pinctrl_dev *pc, struct device_node *np,
		    struct pinctrl_map **map, unsigned int *count)
{
	static unsigned long states[] = { 0, 1 };
	struct device_node *pins;
	bool high, low;
	u32 mux;
	int ret;

	*map = NULL;
	*count = 0;
	if (of_node_name_eq(np, "aw36515default"))
		return 0;
	pins = of_get_child_by_name(np, "pins_cmd_dat");
	if (!pins)
		return -EINVAL;
	ret = of_property_read_u32(pins, "pinmux", &mux);
	high = of_property_read_bool(pins, "output-high");
	low = of_property_read_bool(pins, "output-low");
	of_node_put(pins);
	if (ret || mux != (157 << 8) || low == high)
		return -EINVAL;
	*map = kzalloc(sizeof(**map), GFP_KERNEL);
	if (!*map)
		return -ENOMEM;
	(*map)->type = PIN_MAP_TYPE_CONFIGS_PIN;
	(*map)->data.configs.group_or_pin = "HWEN";
	(*map)->data.configs.configs = &states[high];
	(*map)->data.configs.num_configs = 1;
	*count = 1;
	return 0;
}

static void free_map(struct pinctrl_dev *pc, struct pinctrl_map *map, unsigned int count)
{
	kfree(map);
}

static int set_pin(struct pinctrl_dev *pc, unsigned int pin,
		   unsigned long *config, unsigned int count)
{
	if (pin != 157 || count != 1 || *config > 1)
		return -EINVAL;
	hwen = *config;
	if (!hwen)
		enable = timing = main_level = sub_level = 0;
	return 0;
}

static const struct pinctrl_ops ctrl = {
	.get_groups_count = groups, .get_group_name = group_name,
	.dt_node_to_map = map_node, .dt_free_map = free_map,
};
static const struct pinconf_ops conf = { .pin_config_set = set_pin };
static const struct pinctrl_pin_desc pins[] = { PINCTRL_PIN(157, "HWEN") };
static struct pinctrl_desc desc = {
	.name = "torch-virt", .owner = THIS_MODULE, .pins = pins,
	.npins = ARRAY_SIZE(pins), .pctlops = &ctrl, .confops = &conf,
};

static s32 transfer(struct i2c_adapter *bus, u16 addr, unsigned short flags,
		    char rw, u8 cmd, int size, union i2c_smbus_data *data)
{
	if (!hwen || addr != 0x63 || size != I2C_SMBUS_BYTE_DATA)
		goto invalid;
	if (READ_ONCE(nack))
		return -EREMOTEIO;
	if (rw == I2C_SMBUS_READ) {
		if (cmd != 0xa && cmd != 0xb)
			goto invalid;
		data->byte = cmd == 0xa ? 0x12 : 0x34;
		return 0;
	}
	switch (cmd) {
	case 1:
		if (data->byte && timing != 0x0f)
			goto invalid;
		enable = data->byte;
		break;
	case 3:
	case 4:
		break;
	case 5:
		sub_level = data->byte;
		break;
	case 6:
		main_level = data->byte;
		break;
	case 8:
		timing = data->byte;
		break;
	default:
		goto invalid;
	}
	return 0;
invalid:
	errors++;
	return -EIO;
}

static u32 capability(struct i2c_adapter *bus)
{
	return I2C_FUNC_SMBUS_BYTE_DATA;
}

static const struct i2c_algorithm algo = { .smbus_xfer = transfer, .functionality = capability };

static int probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct pinctrl_dev *pc;
	struct i2c_adapter *bus;

	if (!of_device_is_compatible(of_root, "linux,dummy-virt"))
		return -ENODEV;
	pc = devm_pinctrl_register(dev, &desc, NULL);
	if (IS_ERR(pc))
		return PTR_ERR(pc);
	bus = devm_kzalloc(dev, sizeof(*bus), GFP_KERNEL);
	if (!bus)
		return -ENOMEM;
	bus->owner = THIS_MODULE;
	bus->algo = &algo;
	bus->dev.parent = dev;
	bus->dev.of_node = dev->of_node;
	strscpy(bus->name, "torch-virt");
	platform_set_drvdata(pdev, bus);
	return i2c_add_adapter(bus);
}

static void remove_bus(struct platform_device *pdev)
{
	i2c_del_adapter(platform_get_drvdata(pdev));
}

static const struct of_device_id match[] = { { .compatible = "x6833b,torch-virt" }, {} };
static struct platform_driver torch_virt = {
	.probe = probe, .remove = remove_bus,
	.driver = { .name = "torch-virt", .of_match_table = match },
};
module_platform_driver(torch_virt);
MODULE_LICENSE("GPL");
