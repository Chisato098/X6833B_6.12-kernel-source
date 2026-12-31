/* SPDX-License-Identifier: GPL-2.0-only */
/* 5.10 userspace view of the layering ioctl, independent of the BSP types. */
#ifndef X6833B_HWC_LEGACY_H
#define X6833B_HWC_LEGACY_H

#define BITS ((int)sizeof(void *) * 8)
#define LAYERS (BITS == 64 ? 0xc0a86445U : 0xc0886445U)

struct layer {
	uint32_t ovl, format;
	int dataspace;
	uint32_t x, y, width, height;
	int ext;
	uint32_t sx, sy, sw, sh, caps, clip;
	uint8_t compress, secure;
	uint16_t pad;
};

struct hwc_frame {
	struct layer *layers[4];
	int mode[4], mode_idx[4], count[4], head[4], tail[4];
	int hrt_num;
	uint32_t display, list;
	int res;
	uint32_t weight, index;
	void *mml[4];
};

_Static_assert(sizeof(struct layer) == 60, "layer");
_Static_assert(sizeof(struct hwc_frame) == (BITS == 64 ? 168 : 136), "request");

#endif
