// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2017 MediaTek Inc.
 * X6833B PCM voice function based on the in-tree f_via_atc.c rawbulk driver.
 */
#include <linux/module.h>
#include <linux/usb/composite.h>

#include "viatel_rawbulk.h"

static struct usb_function_instance *via_pcv_alloc_inst(void)
{
	return alloc_inst_rawbulk(RAWBULK_TID_PCV);
}

static struct usb_function *via_pcv_alloc(struct usb_function_instance *fi)
{
	return rawbulk_alloc(fi, RAWBULK_TID_PCV);
}

DECLARE_USB_FUNCTION_INIT(via_pcv, via_pcv_alloc_inst, via_pcv_alloc);
MODULE_DESCRIPTION("VIA rawbulk PCM voice function");
MODULE_LICENSE("GPL");
