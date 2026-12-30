/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef TRANS_SCHED_ABI_H
#define TRANS_SCHED_ABI_H

#include <linux/ioctl.h>
#include <linux/types.h>

/* AArch64 trans_sched_ioctl (stock .text+0x22c). */
struct trans_ux {
	__s32 tid;
	__u32 tag;
	__aligned_u64 label;
};

struct trans_report {
	__s32 tid;
	__u32 reserved;
	__aligned_u64 buffer;
	__u32 length;
	__u32 padding;
};

#define TRANS_READ_ENABLE _IOR('T', 1, int)
#define TRANS_WRITE_ENABLE _IOW('T', 2, int)
#define TRANS_WRITE_SCENE _IOW('T', 16, int)
#define TRANS_READ_SCENE _IOR('T', 17, int)
#define TRANS_WRITE_UX _IOW('T', 18, struct trans_ux)
#define TRANS_READ_UX _IOR('T', 19, struct trans_ux)
#define TRANS_REPORT _IOR('T', 20, struct trans_report)
#define TRANS_DUMP _IO('T', 21)

/* is_ux_running_timeout, 0x118c..0x126c. Zero means untagged. */
static inline unsigned int trans_budget_ns(__u32 tag, unsigned int scene)
{
	unsigned int ms;

	switch (tag) {
	case 1: case 2: case 256:
		ms = 64;
		break;
	case 4: case 8:
	case 1U << 24: case 1U << 25: case 1U << 26: case 1U << 27:
		ms = 32;
		break;
	case 512:
		ms = 16;
		break;
	case 1024: case 2048:
		ms = 8;
		break;
	default:
		return 0;
	}
	return (scene == 1 ? 100 : ms) * 1000000U;
}
#endif
