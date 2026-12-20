// SPDX-License-Identifier: GPL-2.0
/*
 * TECNO Spark 20 Pro+ (KJ7 / MT6789) 6.12-lts imgsensor board configuration
 * for S5KHM6SX_MIPI_RAW (cam0), GC32E1_MIPI_RAW (cam1), GC02M1MACRO_MIPI_RAW (cam2).
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/delay.h>
#include <linux/string.h>
#include <linux/i2c.h>

#include "kd_imgsensor.h"
#include "kd_imgsensor_define.h"
#include "kd_imgsensor_errcode.h"
#include "mclk.h"
#include "regulator.h"
#include "gpio.h"
#include "imgsensor_hw.h"
#include "imgsensor_cfg_table.h"
#include "imgsensor_sensor_list.h"
#include "imgsensor_i2c.h"

#ifndef S5KHM6SX_SENSOR_ID
#define S5KHM6SX_SENSOR_ID 0x1AD6
#endif
#ifndef GC32E1_SENSOR_ID
#define GC32E1_SENSOR_ID 0x32E1
#endif
#ifndef GC02M1MACRO_SENSOR_ID
#define GC02M1MACRO_SENSOR_ID 0x02E0
#endif

UINT32 S5KHM6SX_MIPI_RAW_SensorInit(struct SENSOR_FUNCTION_STRUCT **pfFunc);
UINT32 MOT_BOGOTA_GC32E1_MIPI_RAW_SensorInit(struct SENSOR_FUNCTION_STRUCT **pfFunc);
UINT32 GC02M1_MIPI_RAW_SensorInit(struct SENSOR_FUNCTION_STRUCT **pfFunc);

static UINT32 GC32E1_MIPI_RAW_SensorInit(struct SENSOR_FUNCTION_STRUCT **pfFunc)
{
	return MOT_BOGOTA_GC32E1_MIPI_RAW_SensorInit(pfFunc);
}

static UINT32 GC02M1MACRO_MIPI_RAW_SensorInit(struct SENSOR_FUNCTION_STRUCT **pfFunc)
{
	return GC02M1_MIPI_RAW_SensorInit(pfFunc);
}

enum IMGSENSOR_RETURN (*hw_open[IMGSENSOR_HW_ID_MAX_NUM])
	(struct IMGSENSOR_HW_DEVICE **) = {
	imgsensor_hw_mclk_open,
	imgsensor_hw_regulator_open,
	imgsensor_hw_gpio_open
};

struct IMGSENSOR_HW_CFG imgsensor_custom_config[] = {
	{
		IMGSENSOR_SENSOR_IDX_MAIN,
		IMGSENSOR_I2C_DEV_0,
		{
			{IMGSENSOR_HW_PIN_MCLK,       IMGSENSOR_HW_ID_MCLK},
			{IMGSENSOR_HW_PIN_AVDD,       IMGSENSOR_HW_ID_REGULATOR},
			{IMGSENSOR_HW_PIN_DOVDD,      IMGSENSOR_HW_ID_GPIO},
			{IMGSENSOR_HW_PIN_DVDD,       IMGSENSOR_HW_ID_REGULATOR},
			{IMGSENSOR_HW_PIN_AVDD1_GPIO, IMGSENSOR_HW_ID_GPIO},
			{IMGSENSOR_HW_PIN_AFVDD,      IMGSENSOR_HW_ID_REGULATOR},
			{IMGSENSOR_HW_PIN_RST,        IMGSENSOR_HW_ID_GPIO},
			{IMGSENSOR_HW_PIN_NONE,       IMGSENSOR_HW_ID_NONE},
		},
	},
	{
		IMGSENSOR_SENSOR_IDX_SUB,
		IMGSENSOR_I2C_DEV_1,
		{
			{IMGSENSOR_HW_PIN_MCLK,       IMGSENSOR_HW_ID_MCLK},
			{IMGSENSOR_HW_PIN_AVDD1,      IMGSENSOR_HW_ID_REGULATOR},
			{IMGSENSOR_HW_PIN_DOVDD,      IMGSENSOR_HW_ID_GPIO},
			{IMGSENSOR_HW_PIN_DVDD1,      IMGSENSOR_HW_ID_REGULATOR},
			{IMGSENSOR_HW_PIN_AVDD1_GPIO, IMGSENSOR_HW_ID_GPIO},
			{IMGSENSOR_HW_PIN_RST,        IMGSENSOR_HW_ID_GPIO},
			{IMGSENSOR_HW_PIN_NONE,       IMGSENSOR_HW_ID_NONE},
		},
	},
	{
		IMGSENSOR_SENSOR_IDX_MAIN2,
		IMGSENSOR_I2C_DEV_2,
		{
			{IMGSENSOR_HW_PIN_MCLK,       IMGSENSOR_HW_ID_MCLK},
			{IMGSENSOR_HW_PIN_AVDD1,      IMGSENSOR_HW_ID_REGULATOR},
			{IMGSENSOR_HW_PIN_DOVDD,      IMGSENSOR_HW_ID_GPIO},
			{IMGSENSOR_HW_PIN_AVDD1_GPIO, IMGSENSOR_HW_ID_GPIO},
			{IMGSENSOR_HW_PIN_RST,        IMGSENSOR_HW_ID_GPIO},
			{IMGSENSOR_HW_PIN_NONE,       IMGSENSOR_HW_ID_NONE},
		},
	},
	{IMGSENSOR_SENSOR_IDX_NONE}
};

struct IMGSENSOR_HW_POWER_SEQ platform_power_sequence[] = {
	{NULL}
};

struct IMGSENSOR_HW_POWER_SEQ sensor_power_sequence[] = {
	{
		"s5khm6sx_mipi_raw",
		{
			{RST, Vol_Low, 1},
			{AVDD1_GPIO, Vol_High, 1},
			{DOVDD, Vol_1800, 1},
			{AVDD, Vol_2800, 1},
			{DVDD, Vol_1050, 1},
			{AFVDD, Vol_2800, 1},
			{SensorMCLK, Vol_High, 1},
			{RST, Vol_High, 5},
		},
	},
	{
		"gc32e1_mipi_raw",
		{
			{RST, Vol_Low, 1},
			{AVDD1_GPIO, Vol_High, 1},
			{DOVDD, Vol_1800, 1},
			{DVDD1, Vol_1200, 1},
			{AVDD1, Vol_2800, 1},
			{SensorMCLK, Vol_High, 1},
			{RST, Vol_High, 2},
		},
	},
	{
		"gc02m1macro_mipi_raw",
		{
			{RST, Vol_Low, 1},
			{AVDD1_GPIO, Vol_High, 1},
			{DOVDD, Vol_1800, 1},
			{AVDD1, Vol_2800, 1},
			{SensorMCLK, Vol_High, 1},
			{RST, Vol_High, 2},
		},
	},
	{NULL}
};

struct IMGSENSOR_SENSOR_LIST gimgsensor_sensor_list[MAX_NUM_OF_SUPPORT_SENSOR] = {
	{S5KHM6SX_SENSOR_ID, "s5khm6sx_mipi_raw", S5KHM6SX_MIPI_RAW_SensorInit},
	{GC32E1_SENSOR_ID, "gc32e1_mipi_raw", GC32E1_MIPI_RAW_SensorInit},
	{GC02M1MACRO_SENSOR_ID, "gc02m1macro_mipi_raw", GC02M1MACRO_MIPI_RAW_SensorInit},
	{0, {0}, NULL}
};

unsigned int gc08a8_read_region(struct i2c_client *client, unsigned int addr,
				unsigned char *data, unsigned int size)
{
	return 0;
}
EXPORT_SYMBOL(gc08a8_read_region);
