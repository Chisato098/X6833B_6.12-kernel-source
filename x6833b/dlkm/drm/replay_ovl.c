// SPDX-License-Identifier: GPL-2.0-only
/* QEMU only. Use the real MT6789 layer configuration with a RAM register file. */
#include "platform/mtk_drm_6789.h"
#include "kms_replay.h"

struct cmdq_pkt replay_ovl_packet;
static u32 registers[4096];
static int packet_error;
static struct mtk_disp_ovl overlay = {
	.ddp_comp = {
		.id = DDP_COMPONENT_OVL0_2L,
		.funcs = &mtk_disp_ovl_funcs,
		.regs = (void __iomem *)registers,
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

void replay_plane_update(struct drm_crtc *crtc, struct drm_plane *plane,
			 struct mtk_plane_state *state)
{
	struct mtk_ddp_comp *comp = &overlay.ddp_comp;

	comp->mtk_crtc = to_mtk_crtc(crtc);
	comp->dev = crtc->dev->dev;
	state->crtc = crtc;
	mtk_ddp_comp_layer_config(comp, plane->index, state, &replay_ovl_packet);
}

void replay_plane_disable(struct drm_crtc *crtc, struct drm_plane *plane,
			  struct mtk_plane_state *state)
{
	mtk_ovl_layer_off(&overlay.ddp_comp, plane->index, LYE_NORMAL, &replay_ovl_packet);
}
