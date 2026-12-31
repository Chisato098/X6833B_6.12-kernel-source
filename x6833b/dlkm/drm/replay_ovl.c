// SPDX-License-Identifier: GPL-2.0-only
/* QEMU only. Use the real MT6789 layer configuration with a RAM register file. */
#include "platform/mtk_drm_6789.h"
#include "kms_replay.h"

struct cmdq_pkt replay_ovl_packet;
/* OVL0_2L at 0, OVL0 at 0x1000, GCE backup slots at 0x2000. */
static u32 registers[3 * SZ_4K / sizeof(u32)];
static int packet_error;
static struct mtk_disp_ovl overlay = {
	.ddp_comp = {
		.id = DDP_COMPONENT_OVL0_2L,
		.funcs = &mtk_disp_ovl_funcs,
		.regs = (void __iomem *)registers,
	},
	.data = &mt6789_ovl_driver_data,
};

static struct mtk_disp_ovl second = {
	.ddp_comp = {
		.id = DDP_COMPONENT_OVL0,
		.funcs = &mtk_disp_ovl_funcs,
		.regs = (void __iomem *)registers + SZ_4K,
		.regs_pa = SZ_4K,
	},
	.data = &mt6789_ovl_driver_data,
};

int replay_ovl_write(dma_addr_t addr, u32 value, u32 mask)
{
	if (addr >= sizeof(registers) || !IS_ALIGNED(addr, 4)) {
		packet_error = -ERANGE;
		return packet_error;
	}
	registers[addr / 4] &= ~mask;
	registers[addr / 4] |= value & mask;
	return 0;
}

int replay_read_ovl(struct drm_device *dev, void *data, struct drm_file *file)
{
	u32 *offset = data;

	if (*offset >= sizeof(registers) || !IS_ALIGNED(*offset, 4))
		return -EINVAL;
	*offset = registers[*offset / 4];
	return packet_error;
}

void replay_bind_ovl(struct drm_crtc *crtc, struct mtk_ddp_comp *output)
{
	static struct mtk_ddp_comp *path[] = { &overlay.ddp_comp, &second.ddp_comp, NULL, NULL };
	struct mtk_drm_private *priv = crtc->dev->dev_private;
	struct mtk_drm_crtc *screen = to_mtk_crtc(crtc);
	struct mtk_crtc_ddp_ctx *ctx = &screen->ddp_ctx[DDP_MAJOR];

	static_assert(DISP_SLOT_SIZE < SZ_4K);
	path[2] = replay_ccorr_caps();
	path[3] = output;
	for (int i = 0; i < ARRAY_SIZE(path); i++) {
		path[i]->mtk_crtc = screen;
		path[i]->dev = crtc->dev->dev;
		priv->ddp_comp[path[i]->id] = path[i];
	}
	ctx->ddp_comp[0] = path;
	ctx->ddp_comp_nr[0] = ARRAY_SIZE(path);
	ctx->output_comp = output;
	screen->gce_obj.buf.va_base = (void *)registers + SZ_8K;
	screen->gce_obj.buf.pa_base = SZ_8K;
}
