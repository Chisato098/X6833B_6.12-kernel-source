// SPDX-License-Identifier: GPL-2.0-only
/* Kbuild includes a single unmodified component above this test-only binding. */
#include "pq_replay.h"

#if defined(REPLAY_aal) || defined(REPLAY_ccorr)
static int bind_leds(struct drm_device *dev)
{
	if (dev) {
		g_drm_dev = dev;
		return mtk_leds_register_notifier(&leds_init_notifier);
	}
	mtk_leds_unregister_notifier(&leds_init_notifier);
	g_drm_dev = NULL;
	return 0;
}
#endif

#if defined(REPLAY_aal)
int replay_aal(struct mtk_ddp_comp *comp, struct drm_device *dev)
{
	struct mtk_disp_aal *aal = comp_to_aal(comp);

	if (!dev)
		return bind_leds(NULL);
	comp->funcs = &mtk_disp_aal_funcs;
	disp_aal_data_init(comp);
	/* The real probe starts a DRE3 thread. DRE2 only needs the EOF/SOF path. */
	atomic_set(&aal->first_frame, 0);
	atomic_set(&aal->is_clock_on, 1);
	return bind_leds(dev);
}

void replay_eof(struct mtk_ddp_comp *comp)
{
	disp_aal_on_end_of_frame(comp, AAL_IRQ_OF_END);
}
#elif defined(REPLAY_ccorr)
int replay_ccorr(struct mtk_ddp_comp *comp, struct drm_device *dev)
{
	if (!dev)
		return bind_leds(NULL);
	comp->funcs = &mtk_disp_ccorr_funcs;
	disp_ccorr_init_primary_data(comp);
	disp_ccorr_update_ccorr_base(comp);
	return bind_leds(dev);
}
#elif defined(REPLAY_color)
int replay_color(struct mtk_ddp_comp *comp, struct drm_device *dev)
{
	comp->funcs = &mtk_disp_color_funcs;
	disp_color_init_primary_data(comp);
	return 0;
}
#elif defined(REPLAY_gamma)
int replay_gamma(struct mtk_ddp_comp *comp, struct drm_device *dev)
{
	struct mtk_disp_gamma *gamma = comp_to_gamma(comp);
	struct mtk_disp_gamma_primary *p = gamma->primary_data;

	if (!dev) {
		for (int i = 0; i < GAMMA_CMDQ_MAX; i++)
			cmdq_pkt_destroy(p->sram_pkt[i]);
		kfree(p->cb_data);
		return 0;
	}
	comp->funcs = &mtk_disp_gamma_funcs;
	gamma->data = &legacy_driver_data;
	disp_gamma_init_primary_data(comp);
	atomic_set(&gamma->clock_ref, 1);
	return p->sram_pkt[0] && p->sram_pkt[1] && p->cb_data ? 0 : -ENOMEM;
}
#elif defined(REPLAY_dither)
int replay_dither(struct mtk_ddp_comp *comp, struct drm_device *dev)
{
	comp->funcs = &mtk_disp_dither_funcs;
	atomic_set(&comp_to_dither(comp)->is_clock_on, 1);
	return 0;
}
#endif
