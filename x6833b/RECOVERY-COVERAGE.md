# Recovery-only 5.10 to 6.12 coverage

Reference: [290e6b3ebd80](https://github.com/opek098/ofox_tree_X6833B/tree/290e6b3ebd80403e755e495288735e0bd30b6d40).

209 stock files / 199 stock load entries. Original E3 baseline: 188 staged 6.12 files (including dependency providers), 9,037 matching imported-symbol CRCs. The original E3 failed physically at TKV; the separate E3.1 TKV-only repair has 9,038 matching CRCs and the owner reports a successful phone boot (2026-12-29). This is not complete hardware validation. See RECOVERY-BRINGUP.md.

**Offline candidates, not a complete or hardware-validated recovery.** All staged modules require the matching kernel. E1/E2 are unchanged. An export/alias difference requires review; equal names do not establish the same data layout or hardware behavior.

Status counts: automatic=168, built-in=3, held=15, optional=6, unresolved=17.

| Stock file | 6.12 candidate | Status | Export names missing | Note |
| --- | --- | --- | ---: | --- |
| `8250_mtk.ko` | `8250_mtk.ko` | automatic | 3 | Staged candidate; physical operation remains unverified. |
| `adapter_class.ko` | `adapter_class.ko` | automatic | 1 | Staged candidate; physical operation remains unverified. |
| `aee_aed.ko` | `aee_aed.ko` | automatic | 1 | Staged candidate; physical operation remains unverified. |
| `aee_hangdet.ko` | `aee_hangdet.ko` | automatic | 1 | Staged candidate; physical operation remains unverified. |
| `aee_rs.ko` | `aee_rs.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `arm_dsu_pmu.ko` | `arm_dsu_pmu.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `atomic_info.ko` | `atomic_info.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `aw862xx_haptic.ko` | `aw862xx_haptic.ko` | held | 0 | GPL source port is held: stock FF/streaming ABI, motor calibration, firmware and physical haptics unvalidated. |
| `blocktag.ko` | `blocktag.ko` | automatic | 29 | Staged candidate; physical operation remains unverified. |
| `bootprof.ko` | `bootprof.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `cfg80211.ko` | `cfg80211.ko` | automatic | 12 | Staged candidate; physical operation remains unverified. |
| `charger_class.ko` | `charger_class.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-bringup.ko` | `clk-bringup.ko` | held | 0 | Bring-up clocks; not the normal MT6789 clock providers. |
| `clk-chk-mt6789.ko` | `clk-chk-mt6789.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-common.ko` | `clk-common.ko` | automatic | 4 | Staged candidate; physical operation remains unverified. |
| `clk-dbg-mt6789.ko` | `clk-dbg-mt6789.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-disable-unused.ko` | `clk-disable-unused.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-fmeter-mt6789.ko` | `clk-fmeter-mt6789.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-mt6789-audiosys.ko` | `clk-mt6789-audiosys.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-mt6789-bus.ko` | `clk-mt6789-bus.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-mt6789-cam.ko` | `clk-mt6789-cam.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-mt6789-disp_dsc.ko` | `clk-mt6789-disp_dsc.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-mt6789-i2c.ko` | `clk-mt6789-i2c.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-mt6789-img.ko` | `clk-mt6789-img.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-mt6789-impen.ko` | `clk-mt6789-impen.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-mt6789-mfgcfg.ko` | `clk-mt6789-mfgcfg.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-mt6789-mmsys.ko` | `clk-mt6789-mmsys.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-mt6789-vcodec.ko` | `clk-mt6789-vcodec.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clk-mt6789.ko` | `clk-mt6789.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `clkbuf.ko` | `clkbuf.ko` | automatic | 11 | Staged candidate; physical operation remains unverified. |
| `cmdq-platform-mt6789.ko` | `cmdq-platform-mt6789.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `cmdq_helper_inf.ko` | `cmdq_helper_inf.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `cqhci.ko` | `cqhci.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `dbgtop-drm.ko` | `dbgtop-drm.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `device-apc-common.ko` | `device-apc-common.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `device-apc-mt6789.ko` | `device-apc-mt6789.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `emi-mpu.ko` | `emi-mpu.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `emi.ko` | `emi.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `extcon-mtk-usb.ko` | `extcon-mtk-usb.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `extdev_io_class.ko` | `extdev_io_class.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `fair.ko` | `unresolved` | unresolved | - | Vendor scheduler hooks/data interfaces have no validated 6.12 implementation. |
| `fs3xxx_haptic.ko` | `unresolved` | unresolved | - | 126 matching imports; actual RAM loader, full probe/lifecycle and proc/mmap/I2C streaming have guarded RAM tests. Complete stock FF/RTP/calibration, real firmware, suspend and motor behavior remain unvalidated; not staged. |
| `gpueb.ko` | `unresolved` | unresolved | - | Actual OF memory parser/getters pass 5,083 RAM/fault checks x3; reservation ownership, complete probe/IPI/logger/firmware remain unvalidated. |
| `i2c-mt65xx.ko` | `i2c-mt65xx.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `ili7807s_fhdp_dsi_vdo_txd_boe_120hz_x6833b.ko` | `panel-x6833b.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `industrialio-triggered-buffer.ko` | `industrialio-triggered-buffer.ko` | automatic | 2 | Staged candidate; physical operation remains unverified. |
| `iommu_debug.ko` | `iommu_debug.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `iommu_secure.ko` | `iommu_secure.ko` | automatic | 4 | Staged candidate; physical operation remains unverified. |
| `iommu_test.ko` | `iommu_test.ko` | held | 0 | IOMMU self-test is not a recovery service. |
| `irq-dbg.ko` | `irq-dbg.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `isee.ko` | `isee.ko` | held | 1 | Alternative TEE; this board uses its existing Trustonic OEM stack. |
| `kfifo_buf.ko` | `kfifo_buf.ko` | automatic | 1 | Staged candidate; physical operation remains unverified. |
| `leds-mtk-disp.ko` | `leds-mtk-disp.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `leds-mtk-pwm.ko` | `leds-mtk-pwm.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `leds-mtk.ko` | `leds-mtk.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `load_track.ko` | `load_track.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `log_store.ko` | `log_store.ko` | automatic | 1 | Staged candidate; physical operation remains unverified. |
| `lzo-rle.ko` | `built-in` | built-in | - | Built into the matching 6.12 kernel; no duplicate .ko required. |
| `lzo.ko` | `built-in` | built-in | - | Built into the matching 6.12 kernel; no duplicate .ko required. |
| `mac80211.ko` | `mac80211.ko` | automatic | 3 | Staged candidate; physical operation remains unverified. |
| `mcDrvModule.ko` | `mcDrvModule.ko` | automatic | 2 | Staged candidate; physical operation remains unverified. |
| `mediatek-cpufreq-hw.ko` | `mediatek-cpufreq-hw.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mediatek-drm.ko` | `mediatek-drm.ko` | automatic | 13 | Staged candidate; physical operation remains unverified. |
| `meta.ko` | `unresolved` | unresolved | - | usb_meta lifecycle/stock alias/log ABI pass 1,668 dummy-USB assertions; bootstrap, physical factory USB/ADB ownership and host I/O remain unreviewed. |
| `mkp.ko` | `mkp.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mmprofile.ko` | `mmprofile.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mmqos-common.ko` | `mmqos-common.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mmqos-mt6789.ko` | `mmqos-mt6789.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `monitor_hang.ko` | `monitor_hang.ko` | automatic | 4 | Staged candidate; physical operation remains unverified. |
| `mrdump.ko` | `mrdump.ko` | automatic | 6 | Staged candidate; physical operation remains unverified. |
| `mt6358-regulator.ko` | `mt6358-regulator.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mt6358_battery.ko` | `mt6358_battery.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mt635x-auxadc.ko` | `mt635x-auxadc.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mt6375-adc.ko` | `mt6375-adc.ko` | optional | 0 | Staged candidate; physical operation remains unverified. |
| `mt6375-auxadc.ko` | `mt6375-auxadc.ko` | optional | 0 | Staged candidate; physical operation remains unverified. |
| `mt6375.ko` | `mt6375.ko` | optional | 0 | Staged candidate; physical operation remains unverified. |
| `mt6397.ko` | `mt6397.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mt63xx-debug.ko` | `mt63xx-debug.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mt6577_auxadc.ko` | `mt6577_auxadc.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mt6789_dcm.ko` | `mt6789_dcm.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-cmdq-drv-ext.ko` | `mtk-cmdq-drv-ext.ko` | automatic | 2 | Staged candidate; physical operation remains unverified. |
| `mtk-cqdma.ko` | `mtk-cqdma.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-dvfsrc-devfreq.ko` | `mtk-dvfsrc-devfreq.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-dvfsrc-helper.ko` | `mtk-dvfsrc-helper.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-dvfsrc-regulator.ko` | `mtk-dvfsrc-regulator.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-dvfsrc.ko` | `mtk-dvfsrc.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-emi.ko` | `mtk-emi.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-icc-core.ko` | `mtk-icc-core.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-kpd.ko` | `mtk-kpd.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-mbox-mailbox.ko` | `mtk-mbox-mailbox.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-mbox.ko` | `mtk-mbox.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-mmc-autok.ko` | `unresolved` | unresolved | - | 6.12 mtk-mmc includes tuning internally; legacy 18-export AutoK API is not reproduced or claimed equivalent. |
| `mtk-mmc-dbg.ko` | `mtk-mmc-dbg.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-mmc.ko` | `mtk-mmc.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-mmdvfs-debug.ko` | `mtk-mmdvfs-debug.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-mmdvfs.ko` | `mtk-mmdvfs.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-mml.ko` | `mtk-mml.ko` | automatic | 4 | Staged candidate; physical operation remains unverified. |
| `mtk-pm-domain-disable-unused.ko` | `mtk-pm-domain-disable-unused.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-pmic-keys.ko` | `mtk-pmic-keys.ko` | automatic | 3 | Staged candidate; physical operation remains unverified. |
| `mtk-pmic-wrap.ko` | `mtk-pmic-wrap.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-scpsys-bringup.ko` | `mtk-scpsys-bringup.ko` | held | 0 | Bring-up power-domain provider; conflicts with normal provider. |
| `mtk-scpsys-mt6789.ko` | `mtk-scpsys-mt6789.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-scpsys.ko` | `mtk-scpsys.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-smi-dbg.ko` | `mtk-smi-dbg.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-smi.ko` | `mtk-smi.ko` | automatic | 4 | Staged candidate; physical operation remains unverified. |
| `mtk-socinfo.ko` | `mtk-socinfo.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-spmi-pmic.ko` | `mtk-spmi-pmic.ko` | held | 0 | No SPMI host in the inspected recovery DT. |
| `mtk-ssc.ko` | `mtk-ssc.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-swpm-perf-arm-pmu.ko` | `mtk-swpm-perf-arm-pmu-legacy.ko` | optional | 0 | Staged candidate; physical operation remains unverified. |
| `mtk-uart-apdma.ko` | `mtk-uart-apdma.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_battery_oc_throttling.ko` | `mtk_battery_oc_throttling.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_bp_thl.ko` | `mtk_bp_thl.ko` | automatic | 1 | Staged candidate; physical operation remains unverified. |
| `mtk_charger_algorithm_class.ko` | `mtk_charger_algorithm_class.ko` | automatic | 3 | Staged candidate; physical operation remains unverified. |
| `mtk_charger_framework.ko` | `mtk_charger_framework.ko` | automatic | 10 | Staged candidate; physical operation remains unverified. |
| `mtk_chg_det.ko` | `mtk_chg_det.ko` | held | 0 | RAM IIO/provider tests only; physical PMIC/BC1.2/charging unverified. |
| `mtk_chg_type_det.ko` | `mtk_chg_type_det.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_dcm.ko` | `mtk_dcm.ko` | automatic | 1 | Staged candidate; physical operation remains unverified. |
| `mtk_disp_notify.ko` | `mtk_disp_notify.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_dramc.ko` | `mtk_dramc.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_dynamic_loading_throttling.ko` | `mtk_dynamic_loading_throttling.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_gpu_hal.ko` | `mtk_gpu_hal.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_gpufreq_wrapper.ko` | `mtk_gpufreq_wrapper_legacy.ko` | automatic | 9 | Staged candidate; physical operation remains unverified. |
| `mtk_iommu.ko` | `mtk_iommu.ko` | automatic | 1 | Staged candidate; physical operation remains unverified. |
| `mtk_low_battery_throttling.ko` | `mtk_low_battery_throttling.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_mdpm.ko` | `mtk_mdpm.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_mm_heap.ko` | `system_heap.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_panel_ext.ko` | `mtk_panel_ext.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_pbm.ko` | `mtk_pbm.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_pd_adapter.ko` | `mtk_pd_adapter.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_pd_charging.ko` | `mtk_pd_charging.ko` | held | 0 | PD policy and physical charger providers unverified. |
| `mtk_pep.ko` | `mtk_pep.ko` | held | 0 | Fast-charge policy and physical charger providers unverified. |
| `mtk_pep20.ko` | `mtk_pep20.ko` | held | 0 | Fast-charge policy and physical charger providers unverified. |
| `mtk_pep40.ko` | `mtk_pep40.ko` | held | 0 | Fast-charge policy and physical charger providers unverified. |
| `mtk_pep50.ko` | `mtk_pep50.ko` | held | 1 | Fast-charge policy and physical charger providers unverified. |
| `mtk_printk_ctrl.ko` | `mtk_printk_ctrl.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_rpmsg_mbox.ko` | `mtk_rpmsg_mbox.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_slbc.ko` | `mtk_slbc.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_sync.ko` | `mtk_sync.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_tinysys_ipi.ko` | `mtk_tinysys_ipi.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `mtk_tran_hvdcp20.ko` | `unresolved` | unresolved | - | Shared stock-sequence voltage component has RAM supplier/fault/lifetime tests; full algorithm/PCB/bypass/USB owner/physical charging remain unported. |
| `mtk_tran_tc30.ko` | `unresolved` | unresolved | - | Shared stock-sequence voltage component has RAM supplier/fault/lifetime tests; full algorithm/PCB/bypass/USB owner/physical charging remain unported. |
| `mtk_wdt.ko` | `mtk_wdt.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `musb_boost.ko` | `musb_boost.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `musb_hdrc.ko` | `musb_hdrc.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `musb_main.ko` | `musb_main.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `nfc_i2c.ko` | `nfc_i2c.ko` | automatic | 2 | Staged candidate; physical operation remains unverified. |
| `nt36672e_fhdp_dsi_vdo_hx_hx_120hz_x6833b.ko` | `panel-x6833b.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `nvmem_mtk-devinfo.ko` | `nvmem_mtk-devinfo.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `pca_rfc_ta.ko` | `unresolved` | unresolved | - | RS4 RFC driver is not a validated replacement for the X6833B multi-module charger policy. |
| `pd-chk-mt6789.ko` | `pd-chk-mt6789.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `pd_dbg_info.ko` | `pd_dbg_info.ko` | automatic | 2 | Staged candidate; physical operation remains unverified. |
| `phy-generic.ko` | `phy-generic.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `phy-mtk-tphy.ko` | `phy-mtk-tphy.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `phy-mtk-ufs.ko` | `phy-mtk-ufs.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `pidmap.ko` | `pidmap.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `pinctrl-mt6789.ko` | `pinctrl-mt6789.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `pinctrl-mtk-common-v2_debug.ko` | `pinctrl-mtk-common-v2_debug.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `pinctrl-mtk-v2.ko` | `pinctrl-mtk-v2.ko` | automatic | 1 | Staged candidate; physical operation remains unverified. |
| `pmic_lbat_service.ko` | `pmic_lbat_service.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `prop_ta_class.ko` | `prop_ta_class.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `pwm-mtk-disp.ko` | `pwm-mtk-disp.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `reboot-mode.ko` | `reboot-mode.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `regmap-spmi.ko` | `built-in` | built-in | - | Built into the matching 6.12 kernel; no duplicate .ko required. |
| `regulator-vibrator.ko` | `regulator-vibrator.ko` | optional | 0 | Staged candidate; physical operation remains unverified. |
| `reset-ti-syscon.ko` | `reset-ti-syscon.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `rfc_ta.ko` | `unresolved` | unresolved | - | RS4 RFC driver is not a validated replacement for the X6833B multi-module charger policy. |
| `rpmb-mtk.ko` | `rpmb-mtk.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `rpmb.ko` | `rpmb.ko` | automatic | 11 | Staged candidate; physical operation remains unverified. |
| `rt4831a_drv.ko` | `rt4831a_drv.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `rt5133-regulator.ko` | `rt5133-regulator.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `rt9471.ko` | `rt9471.ko` | held | 0 | Stock uses richtek,swchg; binding/charger-class integration unverified. |
| `rt_pd_manager.ko` | `rt_pd_manager.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `rtc-mt6397.ko` | `rtc-mt6397.ko` | automatic | 1 | Staged candidate; physical operation remains unverified. |
| `sc8548_charger.ko` | `sc8548_charger.ko` | held | 0 | Stock primary/secondary roles and IRQ bindings unverified. |
| `sd_tray.ko` | `sd_tray.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `sec-rng.ko` | `sec-rng.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `sec.ko` | `sec.ko` | automatic | 2 | Staged candidate; physical operation remains unverified. |
| `spi-mt65xx.ko` | `spi-mt65xx.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `spmi-mtk-pmif.ko` | `unresolved` | unresolved | - | 335 matching closure imports; private controller state/request checks pass 4,453 RAM-MMIO assertions x3. DT/debug/routing/IRQ teardown unvalidated; no inspected SPMI host. |
| `syscon-reboot-mode.ko` | `syscon-reboot-mode.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `system_heap.ko` | `system_heap.ko` | automatic | 1 | Staged candidate; physical operation remains unverified. |
| `tcpc_class.ko` | `tcpc_class.ko` | automatic | 36 | Staged candidate; physical operation remains unverified. |
| `tcpc_rt1711h.ko` | `tcpc_rt1711h.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `tcpci_late_sync.ko` | `tcpci_late_sync.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `teeperf.ko` | `teeperf.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `thermal_interface.ko` | `thermal_interface.ko` | automatic | 3 | Staged candidate; physical operation remains unverified. |
| `tinysys-scmi.ko` | `tinysys-scmi.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `tkv.ko` | `tkv.ko` | automatic | 0 | Original E3 fails after LK rewrites the model; E3.1 DT-aware repair passes synthetic regressions and the owner reports a successful phone boot. |
| `tkv_recovery.ko` | `tkv_recovery.ko` | held | 0 | Recovery/debug variant; keep the normal TKV provider. |
| `tnek.ko` | `tnek.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `tran_auto_test.ko` | `unresolved` | unresolved | - | Factory power-supply/sysfs interfaces and charger-policy integration still need a port. |
| `tran_battery_aging.ko` | `unresolved` | unresolved | - | Depends on the unresolved tran_chg aging/coulomb interfaces. |
| `tran_chg.ko` | `unresolved` | unresolved | - | Transsion JEITA/thermal/current policy has no validated 6.12 replacement. |
| `tran_common_class.ko` | `tran_common_class.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `tran_drm_panel_i2c.ko` | `panel-x6833b.ko` | automatic | 3 | Staged candidate; physical operation remains unverified. |
| `tran_expand_key.ko` | `unresolved` | unresolved | - | Long-press timers/reboot/hang hooks need a real lifecycle-safe 6.12 port, not empty exports. |
| `tran_fp.ko` | `unresolved` | unresolved | - | SPI/panel/Trustonic transport and device-specific fingerprint protocol remain unported. |
| `tran_otg.ko` | `unresolved` | unresolved | - | OTG thermal/voltage protection and charger/adapter callbacks remain unported. |
| `tran_perf_util.ko` | `tran_perf_util.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `tran_rhi.ko` | `tran_rhi.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `transsion_touch.ko` | `x6833b-nvt.ko` | automatic | 5 | Staged candidate; physical operation remains unverified. |
| `transsion_tranlog.ko` | `transsion_tranlog.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `ufs-mediatek-dbg.ko` | `ufs-mediatek-dbg.ko` | automatic | 2 | Staged candidate; physical operation remains unverified. |
| `ufs-mediatek-mod.ko` | `ufs-mediatek-mod.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `uload_ind.ko` | `uload_ind.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
| `usb_switch.ko` | `unresolved` | unresolved | - | USB D+/D- switching and RFC policy depend on unresolved factory/charger modules. |
| `vcp_status.ko` | `vcp_status.ko` | optional | 3 | Staged candidate; physical operation remains unverified. |
| `zram.ko` | `zram.ko` | automatic | 3 | Staged candidate; physical operation remains unverified. |
| `zsmalloc.ko` | `zsmalloc.ko` | automatic | 0 | Staged candidate; physical operation remains unverified. |
