// SPDX-License-Identifier: GPL-2.0-only
/* QEMU only. The real PQ engines target private arrays, never physical MMIO. */
#include <linux/module.h>
#include <linux/leds-mtk.h>
#include <drm/drm_device.h>
#include <drm/drm_encoder.h>
#include "mtk_drm_drv.h"
#include "mtk_dsi.h"
#include "mtk_disp_aal.h"
#include "mtk_disp_ccorr.h"
#include "mtk_disp_color.h"
#include "mtk_disp_dither.h"
#include "mtk_disp_gamma.h"
#include "mtk_disp_pq_helper.h"
#include "platform/mtk_drm_6789.h"
#include "pq_replay.h"
#include "kms_replay.h"

enum engine { COLOR, CCORR, AAL, GAMMA, DITHER, OUTPUT };

static struct mtk_dsi dsi;
static struct mtk_connector_state connector;
static struct mtk_panel_params panel;
static struct mtk_panel_ext extension = { .params = &panel };
static struct mtk_disp_aal_primary light;
static struct mtk_disp_ccorr_primary correction;
static struct mtk_disp_color_primary color;
static struct mtk_disp_dither_primary dither;
static struct mtk_disp_pure_clr_data pure;
static struct mtk_disp_gamma_primary gamma_state;
static struct mtk_disp_aal al = { .primary_data = &light, .data = &mt6789_aal_driver_data };
static struct mtk_disp_ccorr cc = {
	.primary_data = &correction, .data = &mt6789_ccorr_driver_data, .is_linear = 1,
};
static struct mtk_disp_color co = { .primary_data = &color, .data = &mt6789_color_driver_data };
static struct mtk_disp_dither di = { .primary_data = &dither, .data = &mt6789_dither_driver_data };
static struct mtk_disp_gamma ga = { .primary_data = &gamma_state };
static struct mtk_ddp_comp *path[] = {
	&co.ddp_comp, &cc.ddp_comp, &al.ddp_comp, &ga.ddp_comp, &di.ddp_comp, &dsi.ddp_comp,
};
static struct mtk_drm_crtc *screen;
static struct pq_common_data pq;
static struct cmdq_client channel;
static u32 regs[ARRAY_SIZE(path)][4096];
static u32 sram[2][2][1024];
static unsigned int packets, completions, wait_eof, sram_loads, updates, flips;
static int error;
static bool fail_flush, fail_upload, fail_create, fail_word;
static struct led_classdev *backlight;

#define REG(engine, off) regs[engine][(off) / 4]
#define EVENT_ID 123
#define CONNECTOR_ID 47

struct replay_write {
	u32 engine, offset, value, mask;
};

struct replay_packet {
	struct cmdq_pkt pkt;
	unsigned int count;
	bool waits;
	struct replay_write writes[2100];
};

static struct replay_packet *packet(struct cmdq_pkt *pkt)
{
	return container_of(pkt, struct replay_packet, pkt);
}

struct cmdq_pkt *replay_pkt_create(struct cmdq_client *client)
{
	struct replay_packet *p;

	if (client != &channel)
		return NULL;
	if (fail_create) {
		fail_create = false;
		return ERR_PTR(-ENOMEM);
	}
	p = kvzalloc(sizeof(*p), GFP_KERNEL);
	if (!p)
		return NULL;
	p->pkt.cl = client;
	packets++;
	return &p->pkt;
}

void replay_pkt_destroy(struct cmdq_pkt *pkt)
{
	if (pkt) {
		packets--;
		kvfree(packet(pkt));
	}
}

int replay_pkt_wait_no_clear(struct cmdq_pkt *pkt, u16 event)
{
	if (event != EVENT_ID || packet(pkt)->count || packet(pkt)->waits)
		error = -EPROTO;
	packet(pkt)->waits = true;
	wait_eof++;
	return error;
}

s32 replay_pkt_write(struct cmdq_pkt *pkt, struct cmdq_base *base, dma_addr_t addr,
		     u32 value, u32 mask)
{
	struct replay_packet *p = packet(pkt);
	u32 engine = (addr >> 16) - 1, offset = addr & 0xffff;

	if (pkt == &replay_ovl_packet)
		return replay_ovl_write(addr, value, mask);
	if (engine >= OUTPUT || (offset & 3) || offset >= sizeof(regs[0]) ||
	    p->count >= ARRAY_SIZE(p->writes)) {
		error = -ERANGE;
		return error;
	}
	p->writes[p->count++] = (struct replay_write){engine, offset, value, mask};
	return 0;
}

s32 replay_pkt_write_value_addr_reuse(struct cmdq_pkt *pkt, dma_addr_t addr,
				      u32 value, u32 mask, struct cmdq_reuse *reuse)
{
	reuse->offset = packet(pkt)->count;
	if (fail_word && reuse->offset == 777) {
		fail_word = false;
		return -ENOMEM;
	}
	return replay_pkt_write(pkt, NULL, addr, value, mask);
}

void replay_pkt_reuse_value(struct cmdq_pkt *pkt, struct cmdq_reuse *reuse)
{
	struct replay_packet *p = packet(pkt);

	if (reuse->offset >= p->count) {
		error = -EINVAL;
		return;
	}
	p->writes[reuse->offset].value = reuse->val;
	updates++;
}

static bool is_sram(struct cmdq_pkt *pkt)
{
	return pkt == gamma_state.sram_pkt[GAMMA_USERSPACE] ||
		pkt == gamma_state.sram_pkt[GAMMA_RESUME];
}

s32 replay_pkt_refinalize(struct cmdq_pkt *pkt)
{
	if (!is_sram(pkt) || packet(pkt)->count != 2054)
		error = -EPROTO;
	return error;
}

s32 replay_pkt_flush(struct cmdq_pkt *pkt)
{
	struct replay_packet *p = packet(pkt);

	if (is_sram(pkt)) {
		if (fail_upload) {
			fail_upload = false;
			return -EIO;
		}
		sram_loads++;
	} else {
		if (!p->waits) {
			error = -EPROTO;
			return error;
		}
		if (fail_flush) {
			fail_flush = false;
			return -EIO;
		}
		completions++;
	}
	for (unsigned int i = 0; i < p->count; i++) {
		struct replay_write *w = &p->writes[i];
		u32 *reg = &REG(w->engine, w->offset);

		*reg = (*reg & ~w->mask) | (w->value & w->mask);
		if (p->waits && w->engine == GAMMA && w->offset == 0x14)
			flips++;
		if (is_sram(pkt) && w->engine == GAMMA &&
		    w->offset >= 0x700 && w->offset < 0xf00) {
			u32 bank = (REG(GAMMA, 0x14) >> 1) & 1;
			u32 block = REG(GAMMA, 0x100) & 3;
			u32 word = (w->offset - 0x700) / 4;

			sram[bank][word / 256][block * 256 + word % 256] = *reg;
		}
	}
	return error;
}

s32 replay_pkt_flush_threaded(struct cmdq_pkt *pkt, cmdq_async_flush_cb cb, void *data)
{
	int ret = replay_pkt_flush(pkt);

	if (ret)
		return ret;
	cb((struct cmdq_cb_data){ .data = data });
	return 0;
}

static int connector_info(struct mtk_ddp_comp *comp, struct cmdq_pkt *pkt,
			  enum mtk_ddp_io_cmd cmd, void *data)
{
	if (cmd == REQ_PANEL_EXT) {
		*(struct mtk_panel_ext **)data = &extension;
		return 0;
	}
	if (cmd != GET_CONNECTOR_ID)
		return -EINVAL;
	*(u32 *)data = dsi.conn.base.id;
	return 0;
}

static const struct mtk_ddp_comp_funcs output = { .io_cmd = connector_info };

static int observe_led(struct notifier_block *nb, unsigned long event, void *data)
{
	struct led_conf_info *info = data;

	if (info && !strcmp(info->cdev.name, "lcd-backlight"))
		backlight = &info->cdev;
	return NOTIFY_DONE;
}

static struct notifier_block observer = { .notifier_call = observe_led };

/* The KMS and PQ fixtures are mutually exclusive. Both expose the same
 * single linear CCORR0 as the MT6789 panel path to the BSP capability ioctl.
 */
struct mtk_ddp_comp *replay_ccorr_caps(void)
{
	cc.ddp_comp.id = DDP_COMPONENT_CCORR0;
	correction.disp_ccorr_caps.ccorr_bit = 13;
	correction.disp_ccorr_caps.ccorr_linear = 1;
	correction.disp_ccorr_caps.ccorr_number = 1;
	correction.disp_ccorr_number = 1;
	return &cc.ddp_comp;
}

int replay_pq_start(struct drm_device *dev)
{
	static const int ids[] = {
		DDP_COMPONENT_COLOR0, DDP_COMPONENT_CCORR0, DDP_COMPONENT_AAL0,
		DDP_COMPONENT_GAMMA0, DDP_COMPONENT_DITHER0, DDP_COMPONENT_DSI0,
	};
	static struct mtk_aal_feature_option feature = { .mtk_aal_support = 1 };
	struct mtk_drm_private *board = dev->dev_private;
	int ret;

	screen = to_mtk_crtc(board->crtc[0]);
	mutex_init(&screen->lock);
	screen->enabled = true;
	screen->panel_ext = &extension;
	screen->pq_data = &pq;
	screen->crtc_caps.crtc_ability = ABILITY_PQ;
	screen->ddp_ctx[0].ddp_comp[0] = path;
	screen->ddp_ctx[0].ddp_comp_nr[0] = ARRAY_SIZE(path);
	screen->ddp_ctx[0].output_comp = &dsi.ddp_comp;
	screen->gce_obj.client[CLIENT_CFG] = &channel;
	screen->gce_obj.event[EVENT_CMD_EOF] = EVENT_ID;
	init_waitqueue_head(&pq.cfg_done_wq);
	init_waitqueue_head(&pq.pq_hw_relay_cb_wq);
	atomic_set(&pq.cfg_done, 1);
	for (int i = 0; i < ARRAY_SIZE(path); i++) {
		path[i]->id = ids[i];
		path[i]->regs_pa = (i + 1) << 16;
		path[i]->regs = (void __iomem *)regs[i];
		path[i]->mtk_crtc = screen;
		path[i]->dev = dev->dev;
		board->ddp_comp[ids[i]] = path[i];
	}
	dsi.ddp_comp.funcs = &output;
	dsi.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST;
	dsi.encoder.encoder_type = DRM_MODE_ENCODER_DSI;
	dsi.conn.base.id = CONNECTOR_ID;
	dsi.conn.state = &connector.base;
	list_add(&dsi.encoder.head, &dev->mode_config.encoder_list);
	disp_dbg_init(dev);
	light.aal_fo = &feature;
	light.size.width = 1080;
	light.size.height = 2460;
	light.get_size_available = true;
	light.hist.backlight = -1;
	atomic_set(&light.event_en, 1);
	spin_lock_init(&light.hist_lock);
	mutex_init(&light.config_lock);
	mutex_init(&light.clk_lock);
	init_waitqueue_head(&light.hist_wq);
	init_waitqueue_head(&light.size_wq);
	replay_ccorr_caps();
	co.color_dst_w = 1080;
	co.color_dst_h = 2460;
	dither.pure_clr_param = &pure;
	gamma_state.data_mode = 2;
	dither.gamma_data_mode = &gamma_state.data_mode;
	replay_color(path[COLOR], dev);
	replay_dither(path[DITHER], dev);
	ret = replay_gamma(path[GAMMA], dev);
	if (ret)
		goto free_gamma;
	ret = replay_ccorr(path[CCORR], dev);
	if (ret)
		goto free_gamma;
	ret = replay_aal(path[AAL], dev);
	if (!ret) {
		ret = mtk_leds_register_notifier(&observer);
		if (!ret)
			return 0;
		replay_aal(path[AAL], NULL);
	}
	replay_ccorr(path[CCORR], NULL);
free_gamma:
	replay_gamma(path[GAMMA], NULL);
	list_del(&dsi.encoder.head);
	screen = NULL;
	return ret;
}

void replay_pq_stop(void)
{
	mtk_leds_unregister_notifier(&observer);
	backlight = NULL;
	replay_aal(path[AAL], NULL);
	replay_ccorr(path[CCORR], NULL);
	replay_gamma(path[GAMMA], NULL);
	kfree(correction.disp_ccorr_coef);
	list_del(&dsi.encoder.head);
	screen = NULL;
	pr_notice("PQ_STOP:packets=%u completions=%u waits=%u lut=%u reused=%u flips=%u error=%d\n",
		  packets, completions, wait_eof, sram_loads, updates, flips, error);
}

static int check_gain(u32 seed, u32 red, u32 green, u32 blue)
{
	u32 bank = REG(GAMMA, 0x14) & 1;

	if (!atomic_read(&pq.cfg_done) || (REG(GAMMA, 0x20) & 11) != 2 ||
	    bank != (flips & 1) || bank != gamma_state.table_out_sel ||
	    atomic_read(&ga.clock_ref) != 1 || gamma_state.need_refinalize)
		return -EPROTO;
	for (u32 i = 0; i < 1024; i++) {
		u32 r = i + seed, g = 2 * i + seed, b = i + 2 * seed;

		if (gamma_state.gamma_12b_lut.lut_0[i] != (r | (g << 12)) ||
		    gamma_state.gamma_12b_lut.lut_1[i] != b ||
		    sram[bank][0][i] != (DIV_ROUND_CLOSEST(r * red, 8192U) |
					 (DIV_ROUND_CLOSEST(g * green, 8192U) << 12)) ||
		    sram[bank][1][i] != DIV_ROUND_CLOSEST(b * blue, 8192U))
			return -EBADMSG;
	}
	return 0;
}

static int check_lut(u32 seed)
{
	return check_gain(seed, 8192, 8192, 8192);
}

/* Resume after register loss with HAL coefficients already installed. The
 * single linear engine must not be reprogrammed by a non-linear HWC blob.
 */
static int resume_ccorr(bool linear)
{
	struct mtk_ddp_config cfg = { .w = 1080, .h = 2460, .source_bpc = 8 };
	struct cmdq_pkt *pkt = replay_pkt_create(&channel);
	s32 matrix[16] = { [0] = 256, [5] = 512, [10] = 1024, [15] = 1024 };
	unsigned int writes;
	int ret = 0;

	if (IS_ERR_OR_NULL(pkt))
		return -ENOMEM;
	memset(regs[CCORR], 0, sizeof(regs[CCORR]));
	replay_pkt_wait_no_clear(pkt, EVENT_ID);
	path[CCORR]->funcs->config(path[CCORR], &cfg, pkt);
	writes = packet(pkt)->count;
	if (linear && (disp_ccorr_set_color_matrix(path[CCORR], pkt, matrix, 1, true, false) ||
		       packet(pkt)->count != writes))
		ret = -EPROTO;
	if (!ret)
		ret = replay_pkt_flush(pkt);
	replay_pkt_destroy(pkt);
	if (ret || REG(CCORR, 0x30) != ((1080 << 16) | 2460) ||
	    (REG(CCORR, 0x20) & 0x406) != (linear ? 0x402 : 0x406))
		return -EPROTO;
	for (int i = 0; i < 5; i++)
		if (REG(CCORR, 0x80 + i * 4) != (i % 2 ? 0 : 2048 << 16))
			return -EBADMSG;
	return 0;
}

static int resume_gamma(bool fail, bool reset)
{
	struct mtk_ddp_config cfg = { .w = 1080, .h = 2460 };
	struct cmdq_pkt *pkt = replay_pkt_create(&channel);
	u32 bank = gamma_state.table_out_sel;
	int ret;

	if (IS_ERR_OR_NULL(pkt))
		return -ENOMEM;
	if (reset) {
		memset(regs[GAMMA], 0, sizeof(regs[GAMMA]));
		memset(sram, 0, sizeof(sram));
		gamma_state.need_refinalize = true;
	}
	fail_upload = fail;
	replay_pkt_wait_no_clear(pkt, EVENT_ID);
	path[GAMMA]->funcs->config(path[GAMMA], &cfg, pkt);
	ret = replay_pkt_flush(pkt);
	replay_pkt_destroy(pkt);
	if (ret || fail_upload || gamma_state.need_refinalize != fail ||
	    (gamma_state.table_out_sel == bank) != fail)
		return -EPROTO;
	if (fail)
		return (REG(GAMMA, 0x20) & 3) == 1 ? 0 : -EIO;
	return check_gain(14, 1024, 6144, 8192);
}

/* Mirror the first-config caller on a configured single pipe. Check each
 * engine again after userspace has asserted and released its own bypass.
 */
static int check_relay(bool relay)
{
	u32 owner = relay ? BIT(PQ_FEATURE_KRN_OPT_USE_PQ) : 0;

	if (color.relay_state != owner || correction.relay_state != owner ||
	    gamma_state.relay_state != owner || light.relay_state != owner ||
	    dither.relay_state != owner || !!(REG(COLOR, 0x400) & BIT(7)) != relay)
		return -EPROTO;
	for (int i = CCORR; i < OUTPUT; i++)
		if (!!(REG(i, 0x20) & 1) != relay)
			return -EIO;
	return 0;
}

static int option_relay(struct mtk_drm_private *board, bool restore)
{
	bool relay = !mtk_drm_helper_get_opt(board->helper_opt, MTK_DRM_OPT_USE_PQ);
	struct cmdq_pkt *pkt;
	int ret;

	ret = check_relay(restore && relay);
	if (ret)
		return ret;
	if (relay) {
		pkt = replay_pkt_create(&channel);
		if (IS_ERR_OR_NULL(pkt))
			return -ENOMEM;
		replay_pkt_wait_no_clear(pkt, EVENT_ID);
		for (int i = COLOR; i < OUTPUT; i++)
			mtk_ddp_comp_bypass(path[i], !restore, PQ_FEATURE_KRN_OPT_USE_PQ, pkt);
		ret = replay_pkt_flush(pkt);
		replay_pkt_destroy(pkt);
		if (ret)
			return ret;
	}
	ret = check_relay(!restore && relay);
	if (restore && !ret)
		pr_notice("PQ_OPTION:use_pq=%d engines=5 restored=1\n", !relay);
	return ret;
}

/* The only control channel on the lab card supplies frame edges and checks
 * register contents. No target component or address is supplied by the client.
 */
int replay_control(struct drm_device *dev, void *data, struct drm_file *file)
{
	u32 cmd = *(u32 *)data;

	if (!screen || dev != screen->base.dev)
		return -ENODEV;
	if (error || packets != 2)
		return -EPROTO;
	switch (cmd) {
	case 0:
		atomic_set(&pq.pipe_info_filled, 0);
		break;
	case 1:
		atomic_set(&pq.pipe_info_filled, 1);
		break;
	case 2:
		screen->enabled = false;
		break;
	case 3:
		screen->enabled = true;
		break;
	case 4:
		if (!atomic_read(&light.is_init_regs_valid) || REG(AAL, 8) != 2 ||
		    (REG(AAL, 0x3b4) & 16) != 16 || REG(AAL, 0x438) != (191 << 20))
			return -EPROTO;
		break;
	case 5:
		if (!atomic_read(&light.event_en) || !atomic_read(&light.eof_irq_en))
			return -EPROTO;
		for (int i = 0; i < 33; i++) {
			REG(AAL, 0x224 + i * 4) = 520 + i;
			REG(AAL, 0x504 + i * 4) = 901 + i;
		}
		REG(COLOR, 0x74c) = 77;
		replay_eof(path[AAL]);
		path[AAL]->funcs->mutex_sof_irq(path[AAL]);
		path[CCORR]->funcs->mutex_sof_irq(path[CCORR]);
		if (!atomic_read(&al.hist_available) || !atomic_read(&correction.ccorr_get_irq))
			return -EPROTO;
		break;
	case 6:
		if (REG(AAL, 0x214) != 851 || REG(AAL, 0x384) != (432 << 9) ||
		    REG(AAL, 0x438) != (191 << 20) || atomic_read(&al.hist_available))
			return -EPROTO;
		break;
	case 7:
		if (REG(AAL, 0x214) || light.backlight_set || atomic_read(&light.backlight_notified))
			return -EPROTO;
		break;
	case 8:
	case 9:
		if (cc.is_linear != (cmd & 1) || !correction.ccorr_hw_valid ||
		    REG(CCORR, 0x80) != (2048 << 16) || REG(CCORR, 0x88) != (2048 << 16) ||
		    REG(CCORR, 0x90) != (2048 << 16) || !correction.disp_ccorr_coef ||
		    correction.disp_ccorr_coef->linear != cc.is_linear)
			return -EPROTO;
		return resume_ccorr(cc.is_linear);
	case 10:
	case 11:
		if (pq.new_persist_property[0] != (cmd & 1) || pq.new_persist_property[1] ||
		    pq.new_persist_property[2])
			return -EPROTO;
		break;
	case 12:
		if (!color.color_reg_valid || REG(DITHER, 0x118) != 0x3004 ||
		    !color.split_en || color.split_window_x_end != 720 ||
		    color.ncs_tuning_mode || gamma_state.gamma_lut_cur.lut[511] != 511)
			return -EPROTO;
		break;
	case 13:
	case 14:
		return check_lut(cmd);
	case 15:
	case 16: {
		bool on = cmd == 15;

		if (!!(REG(AAL, 0x20) & 1) != on || !!(REG(COLOR, 0x400) & 128) != on ||
		    !!(REG(GAMMA, 0x20) & 1) != on || !!di.primary_data->relay_state != on ||
		    !!correction.relay_state != on)
			return -EPROTO;
		break;
	}
	case 17:
		fail_flush = true;
		break;
	case 18:
		if (atomic_read(&light.event_en) || atomic_read(&correction.ccorr_irq_en))
			return -EPROTO;
		break;
	case 19:
		if (!pure.pure_clr_det || !pq.new_persist_property[2] ||
		    !pq.new_persist_property[1] || pq.new_persist_property[0])
			return -EPROTO;
		break;
	case 20:
		fail_upload = true;
		break;
	case 21:
		if (fail_upload || fail_flush || !atomic_read(&pq.cfg_done))
			return -EPROTO;
		return check_lut(13);
	case 22:
		dsi.conn.base.id = 0;
		backlight = NULL;
		break;
	case 23:
		dsi.conn.base.id = CONNECTOR_ID;
		break;
	case 24:
		/* LED core passes zero without changing the saved user brightness. */
		if (!backlight || backlight->brightness != 1638)
			return -ENODEV;
		backlight->flags |= LED_SUSPENDED;
		return backlight->brightness_set_blocking(backlight, LED_OFF);
	case 25:
		if (!backlight || backlight->brightness != 1638 ||
		    atomic_read(&light.backlight_notified))
			return -EPROTO;
		dsi.conn.base.id = CONNECTOR_ID + 8;
		backlight->flags &= ~LED_SUSPENDED;
		return backlight->brightness_set_blocking(backlight, backlight->brightness);
	case 26:
		return setMaxBrightness(dsi.conn.base.id, 40, true);
	case 27:
		return setMaxBrightness(-1, 100, false);
	case 28:
		return setMaxBrightness(-1, 50, true);
	case 29:
		backlight = NULL;
		break;
	case 30:
		fail_create = true;
		break;
	case 31:
		if (atomic_cmpxchg(&pq.cfg_done, 1, 0) != 1)
			return -EBUSY;
		break;
	case 32:
		if (atomic_cmpxchg(&pq.cfg_done, 0, 1))
			return -EPROTO;
		return check_lut(14);
	case 33:
		if (fail_create || fail_flush || pq.new_persist_property[3] ||
		    pq.new_persist_property[4] || color.relay_state || correction.relay_state ||
		    gamma_state.relay_state || light.relay_state || dither.relay_state)
			return -EPROTO;
		break;
	case 34:
		fail_word = true;
		break;
	case 35:
		return check_gain(14, 4096, 6144, 8192);
	case 36:
		return check_gain(14, 1024, 6144, 8192);
	case 37:
	case 38:
	case 39:
		return resume_gamma(cmd == 37, cmd != 38);
	case 40:
		return setMaxBrightness(dsi.conn.base.id, 0, true);
	case 41:
	case 42:
		return option_relay(dev->dev_private, cmd == 42);
	default:
		return -EINVAL;
	}
	return 0;
}
