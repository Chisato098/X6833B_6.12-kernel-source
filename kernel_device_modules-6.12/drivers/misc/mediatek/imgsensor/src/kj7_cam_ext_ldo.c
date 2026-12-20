// SPDX-License-Identifier: GPL-2.0
/*
 * External camera LDO driver (cam_vdd_ext @ 3-0028 / cam_vdd_extldo) for KJ7.
 * Supports ET5907 / WL2868C 4-channel camera PMIC.
 */
#include <linux/module.h>
#include <linux/i2c.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/mutex.h>
#include <linux/delay.h>
#include <linux/pinctrl/consumer.h>

#include "camera_hw/imgsensor_cfg_table.h"

#define EXT_LDO_REG_ENABLE  0x0e
#define EXT_LDO_REG_LDO1    0x03 /* DVDD1: (uV - 600000) / 6000 */
#define EXT_LDO_REG_LDO2    0x04 /* DVDD2: (uV - 600000) / 6000 */
#define EXT_LDO_REG_LDO3    0x05 /* AVDD1: (uV - 1200000) / 12500 */
#define EXT_LDO_REG_LDO4    0x06 /* AVDD2: (uV - 1200000) / 12500 */

static struct i2c_client *ext_ldo_i2c_client;
static struct pinctrl *ext_ldo_pinctrl;
static struct pinctrl_state *ext_ldo_hwen_high;
static struct pinctrl_state *ext_ldo_hwen_low;
static DEFINE_MUTEX(ext_ldo_mutex);

static void ext_ldo_set_hwen(bool high)
{
	if (!ext_ldo_pinctrl)
		return;
	if (high && !IS_ERR_OR_NULL(ext_ldo_hwen_high))
		pinctrl_select_state(ext_ldo_pinctrl, ext_ldo_hwen_high);
	else if (!high && !IS_ERR_OR_NULL(ext_ldo_hwen_low))
		pinctrl_select_state(ext_ldo_pinctrl, ext_ldo_hwen_low);
}

int single_ldo_control(enum IMGSENSOR_HW_PIN pin, int voltage_uv)
{
	int ret = 0;
	u8 reg = 0, mask = 0, val = 0;
	s32 en_val;

	mutex_lock(&ext_ldo_mutex);
	if (!ext_ldo_i2c_client) {
		mutex_unlock(&ext_ldo_mutex);
		return -ENODEV;
	}

	ext_ldo_set_hwen(true);
	en_val = i2c_smbus_read_byte_data(ext_ldo_i2c_client, EXT_LDO_REG_ENABLE);
	if (en_val < 0) {
		mutex_unlock(&ext_ldo_mutex);
		return en_val;
	}

	switch (pin) {
	case IMGSENSOR_HW_PIN_AVDD:
	case IMGSENSOR_HW_PIN_AVDD1:
		reg = EXT_LDO_REG_LDO3;
		mask = BIT(2);
		val = (voltage_uv >= 1200000) ? ((voltage_uv - 1200000) / 12500) : 0;
		break;
	case IMGSENSOR_HW_PIN_AFVDD:
		reg = EXT_LDO_REG_LDO4;
		mask = BIT(3);
		val = (voltage_uv >= 1200000) ? ((voltage_uv - 1200000) / 12500) : 0;
		break;
	case IMGSENSOR_HW_PIN_DVDD:
	case IMGSENSOR_HW_PIN_DVDD1:
		reg = EXT_LDO_REG_LDO1;
		mask = BIT(0);
		val = (voltage_uv >= 600000) ? ((voltage_uv - 600000) / 6000) : 0;
		break;
	default:
		mutex_unlock(&ext_ldo_mutex);
		return -EINVAL;
	}

	ret = i2c_smbus_write_byte_data(ext_ldo_i2c_client, reg, val);
	if (!ret)
		ret = i2c_smbus_write_byte_data(ext_ldo_i2c_client,
						EXT_LDO_REG_ENABLE,
						(u8)(en_val | mask));
	mutex_unlock(&ext_ldo_mutex);
	return ret;
}
EXPORT_SYMBOL(single_ldo_control);

int single_ldo_disable(enum IMGSENSOR_HW_PIN pin)
{
	int ret = 0;
	u8 mask = 0;
	s32 en_val;

	mutex_lock(&ext_ldo_mutex);
	if (!ext_ldo_i2c_client) {
		mutex_unlock(&ext_ldo_mutex);
		return -ENODEV;
	}

	en_val = i2c_smbus_read_byte_data(ext_ldo_i2c_client, EXT_LDO_REG_ENABLE);
	if (en_val < 0) {
		mutex_unlock(&ext_ldo_mutex);
		return en_val;
	}

	switch (pin) {
	case IMGSENSOR_HW_PIN_AVDD:
	case IMGSENSOR_HW_PIN_AVDD1:
		mask = BIT(2);
		break;
	case IMGSENSOR_HW_PIN_AFVDD:
		mask = BIT(3);
		break;
	case IMGSENSOR_HW_PIN_DVDD:
	case IMGSENSOR_HW_PIN_DVDD1:
		mask = BIT(0);
		break;
	default:
		mutex_unlock(&ext_ldo_mutex);
		return -EINVAL;
	}

	en_val &= ~mask;
	ret = i2c_smbus_write_byte_data(ext_ldo_i2c_client, EXT_LDO_REG_ENABLE, (u8)en_val);
	if ((en_val & 0x0f) == 0)
		ext_ldo_set_hwen(false);
	mutex_unlock(&ext_ldo_mutex);
	return ret;
}
EXPORT_SYMBOL(single_ldo_disable);

static int ext_ldo_i2c_probe(struct i2c_client *client)
{
	ext_ldo_i2c_client = client;
	dev_info(&client->dev, "cam_vdd_ext probed at 0x%02x\n", client->addr);
	return 0;
}

static void ext_ldo_i2c_remove(struct i2c_client *client)
{
	ext_ldo_i2c_client = NULL;
}

static const struct i2c_device_id ext_ldo_i2c_id[] = {
	{ "cam_vdd_ext", 0 },
	{ }
};

static const struct of_device_id ext_ldo_i2c_of_match[] = {
	{ .compatible = "mediatek,cam_vdd_ext" },
	{ }
};

static struct i2c_driver ext_ldo_i2c_driver = {
	.driver = {
		.name = "cam_vdd_ext",
		.of_match_table = ext_ldo_i2c_of_match,
	},
	.probe = ext_ldo_i2c_probe,
	.remove = ext_ldo_i2c_remove,
	.id_table = ext_ldo_i2c_id,
};

static int ext_ldo_probe(struct platform_device *pdev)
{
	ext_ldo_pinctrl = devm_pinctrl_get(&pdev->dev);
	if (!IS_ERR(ext_ldo_pinctrl)) {
		ext_ldo_hwen_high = pinctrl_lookup_state(ext_ldo_pinctrl, "extldo_en_high");
		ext_ldo_hwen_low = pinctrl_lookup_state(ext_ldo_pinctrl, "extldo_en_low");
		ext_ldo_set_hwen(false);
	} else {
		ext_ldo_pinctrl = NULL;
	}
	dev_info(&pdev->dev, "cam_vdd_extldo probed\n");
	return 0;
}

static void ext_ldo_remove(struct platform_device *pdev)
{
	ext_ldo_pinctrl = NULL;
}

static const struct of_device_id ext_ldo_of_match[] = {
	{ .compatible = "mediatek,cam_vdd_extldo" },
	{ }
};

static struct platform_driver ext_ldo_platform_driver = {
	.probe = ext_ldo_probe,
	.remove = ext_ldo_remove,
	.driver = {
		.name = "cam_vdd_extldo",
		.of_match_table = ext_ldo_of_match,
	},
};

int ext_ldo_init(void)
{
	int ret;

	ret = platform_driver_register(&ext_ldo_platform_driver);
	if (ret)
		return ret;
	ret = i2c_add_driver(&ext_ldo_i2c_driver);
	if (ret)
		platform_driver_unregister(&ext_ldo_platform_driver);
	return ret;
}

void ext_ldo_exit(void)
{
	i2c_del_driver(&ext_ldo_i2c_driver);
	platform_driver_unregister(&ext_ldo_platform_driver);
}
