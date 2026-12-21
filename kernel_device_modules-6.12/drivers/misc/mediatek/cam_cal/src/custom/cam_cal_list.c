// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2019 MediaTek Inc.
 * itel RS4 (S666LN) camera EEPROM / OTP calibration table.
 */

#include <linux/kernel.h>
#include "cam_cal_list.h"
#include "eeprom_i2c_common_driver.h"
#include "eeprom_i2c_custom_driver.h"
#include "kd_imgsensor.h"

#define MAX_EEPROM_SIZE_32K 0x8000
#define MAX_EEPROM_SIZE_16K 0x4000

extern unsigned int gc08a8_read_region(struct i2c_client *client,
	unsigned int addr, unsigned char *data, unsigned int size);

struct stCAM_CAL_LIST_STRUCT g_camCalList[] = {
	{0x1AD6, 0xA0, Common_read_region, MAX_EEPROM_SIZE_16K}, /* S5KHM6SX */
	{0x32E1, 0xA2, Common_read_region, MAX_EEPROM_SIZE_16K}, /* GC32E1 */
	{0x02E0, 0xA0, Common_read_region, MAX_EEPROM_SIZE_16K}, /* GC02M1 */
	{HI5022Q_SENSOR_ID, 0xA0, Common_read_region, MAX_EEPROM_SIZE_16K},
	{S5KJN1_SENSOR_ID,  0xA0, Common_read_region, MAX_EEPROM_SIZE_16K},
	{GC08A8_SENSOR_ID,  0xA0, gc08a8_read_region, 0},
	{0, 0, 0}
};

unsigned int cam_cal_get_sensor_list(
	struct stCAM_CAL_LIST_STRUCT **ppCamcalList)
{
	if (ppCamcalList == NULL)
		return 1;

	*ppCamcalList = &g_camCalList[0];
	return 0;
}
