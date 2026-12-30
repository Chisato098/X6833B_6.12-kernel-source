/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MTK_CHARGER_CHECKED_OVP_H
#define _MTK_CHARGER_CHECKED_OVP_H
#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/types.h>
#else
#include <stdbool.h>
#include <errno.h>
#endif

/* MT6357_CHR_CON0 / RG_VCDT_HV_EN, from the supplied MT6357 register header.
 * This is NOT a generic MT63xx layout. The owner must match the PMIC before
 * calling; in particular MT6366/MT6358 must never reach this programming path.
 */
#define MTK_OVP_MT6357_ADDR 0xb88U
#define MTK_OVP_MT6357_MASK (1U << 11)
struct mtk_ovp_io {
	void *data;
	int (*update)(void *data, unsigned int addr, unsigned int mask, unsigned int value);
	int (*read)(void *data, unsigned int addr, unsigned int *value);
};

static inline int mtk_ovp_status(int ret) { return ret > 0 ? -EIO : ret; }
static inline int mtk_ovp_mt6357_program(const struct mtk_ovp_io *io, bool enable)
{
	unsigned int observed, value = enable ? MTK_OVP_MT6357_MASK : 0;
	int ret;
	if (!io || !io->update || !io->read) return -EINVAL;
	ret = mtk_ovp_status(io->update(io->data, MTK_OVP_MT6357_ADDR, MTK_OVP_MT6357_MASK, value));
	if (ret) return ret;
	ret = mtk_ovp_status(io->read(io->data, MTK_OVP_MT6357_ADDR, &observed));
	return ret ?: ((observed & MTK_OVP_MT6357_MASK) == value ? 0 : -EIO);
}
#endif
