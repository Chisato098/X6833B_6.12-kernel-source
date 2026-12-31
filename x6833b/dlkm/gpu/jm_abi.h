/* SPDX-License-Identifier: GPL-2.0-only */
/* Userspace JM ABI used by the two diskless G57 clients. */
#ifndef X6833B_JM_ABI_H
#define X6833B_JM_ABI_H

#define MALI_USE_CSF 0
#define IS_ENABLED(x) 0
#include "../../../vendor/mediatek/kernel_modules/gpu/gpu_mali/mali_avalon/a16w_jm/drivers/gpu/arm/midgard/include/uapi/gpu/arm/midgard/mali_kbase_ioctl.h"

/* The first 48 bytes are common to both v2 encodings, v3 prepends seq_nr. */
struct atom {
	uint64_t jc, cookie[2], extres;
	uint16_t count;
	uint8_t jit[2], dep[4], id, prio, device, slot;
	uint32_t request;
};

struct event {
	uint32_t code;
	uint8_t id, pad[3];
	uint64_t cookie[2];
};

_Static_assert(sizeof(struct atom) == 48 && sizeof(struct event) == 24, "JM layout");
_Static_assert(KBASE_IOCTL_JOB_SUBMIT == 0x40108002, "stock submit");

#endif
