/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef X6833B_TRAN_FP_IOCTL_H
#define X6833B_TRAN_FP_IOCTL_H
#include <linux/ioctl.h>
#include <linux/types.h>
struct tran_fp_key { __u32 key; __s32 value; };
struct tran_fp_chip_info { __u8 vendor, mode, operation, reserved[5]; };
#define TRAN_GF_INIT _IOR('g', 0, __u8)
#define TRAN_GF_EXIT _IO('g', 1)
#define TRAN_GF_RESET _IO('g', 2)
#define TRAN_GF_IRQ_ON _IO('g', 3)
#define TRAN_GF_IRQ_OFF _IO('g', 4)
#define TRAN_GF_CLOCK_ON _IOW('g', 5, __u32)
#define TRAN_GF_CLOCK_OFF _IO('g', 6)
#define TRAN_GF_POWER_ON _IO('g', 7)
#define TRAN_GF_POWER_OFF _IO('g', 8)
#define TRAN_GF_KEY _IOW('g', 9, struct tran_fp_key)
#define TRAN_GF_SLEEP _IO('g', 10)
#define TRAN_GF_FW _IOR('g', 11, __u8)
#define TRAN_GF_REMOVE _IO('g', 12)
#define TRAN_GF_INFO _IOW('g', 13, struct tran_fp_chip_info)
#define TRAN_GF_NAV _IOW('g', 14, __u32)
#define TRAN_CF(n) _IOWR(0xf0, n, __u32)
/* Silead's stock encoded commands are not the Sunwave commands with the same
 * letter. Never dispatch by _IOC_NR alone or accept arbitrary direction/size.
 */
#define TRAN_SIF_DEINIT _IO('s', 0x11)
#define TRAN_SIF_IRQ_ON _IOR('s', 0x0b, __u8)
#define TRAN_SIF_IRQ_OFF _IO('s', 0x0c)
#define TRAN_SIF_IRQ_CLEAR _IO('s', 0x0e)
#define TRAN_SIF_CLOCK_ON _IO('s', 0x17)
#define TRAN_SIF_CLOCK_OFF _IO('s', 0x18)
#define TRAN_SIF_INIT _IOR('s', 0x10, __u8[48])
#define TRAN_SIF_WAIT_IRQ _IOR('s', 0x0d, __u8)
#define TRAN_SIF_IRQ_STATUS _IOR('s', 0x12, __u8)
#define TRAN_SIF_SCREEN_STATUS _IOR('s', 0x14, __u8)
#endif
