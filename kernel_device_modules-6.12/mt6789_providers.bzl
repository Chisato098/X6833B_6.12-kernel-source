# SPDX-License-Identifier: GPL-2.0-only
"""Provider labels for DDK consumers that must agree across boot stages."""

load("@mgk_info//:dict.bzl", "DEFCONFIG_OVERLAYS")
load("@mgk_info//:kernel_version.bzl", "kernel_version")

_X6833B = "x6833b_mt6789_overlay.config" in DEFCONFIG_OVERLAYS.split(" ")
_DRM = "//kernel_device_modules-{}/drivers/gpu/drm/mediatek/mediatek_v2".format(kernel_version)

# The X6833B HX panel, backlight and thermal stack use mediatek-drm. Both
# variants export the FPS callbacks; loading both also duplicates DRM exports.
DRM_FPS_PROVIDER = _DRM + (":mediatek-drm" if _X6833B else "/v1:mediatek_drm_v1")

# The MT6789 DEVAPC platform driver and ADSP require the multi-AO core.
# Register CMDQ and CCCI callbacks on the same notifier list.
DEVAPC_CALLBACK_PROVIDER = "//kernel_device_modules-{}/drivers/soc/mediatek/devapc:device-apc-common{}".format(
    kernel_version,
    "" if _X6833B else "-legacy",
)

# MT6789 uses the carveout implementation. Without ARM_FFA_TRANSPORT the
# alternate target also builds the carveout code and exports the same API.
TRUSTED_MEM_SUBMODULES = [":tmem"] if _X6833B else [":tmem", ":tmem_ffa"]

# The X6833B DT has protected and TUI regions, but no APU or SAPU heap.
SEC_HEAP_DEFINES = ["MTK_SEC_HEAP_NO_APUSYS"] if _X6833B else []

# adsp-v2 is a platform extension for other SoCs. X6833B builds adsp.ko.
AUDIO_IPI_DEFINES = [
    "MTK_AUDIO_IPI_ADSP_BASE_ONLY",
    "MTK_AUDIO_IPI_X6833B",
    "CONFIG_MTK_SCP_AUDIO_MODULE=1",
] if _X6833B else []

# Keep the transport independent of its consumers. The speaker DT nodes
# remain disabled on the shipping board; audio_ipi checks mailbox readiness.
AUDIO_IPI_DEPS = [
    "//kernel_device_modules-{}/drivers/misc/mediatek/scp/rv:scp".format(kernel_version),
    "//kernel_device_modules-{}/sound/soc/mediatek/audio_scp:mtk-scp-audiocommon".format(kernel_version),
] if _X6833B else []

# The X6833B Mali node has no physical-memory-group-manager phandle.
# Kbase still checks the DT at probe time and supplies its native manager.
KBASE_DEFINES = ["MALI_NO_MGM_PRELOAD", "X6833B_GPU_QOS"] if _X6833B else []

# Accept the MT6789 5.10 shared-memory properties when supplied by LK.
SSPM_DEFINES = ["X6833B_SSPM"] if _X6833B else []

# X6833B uses the MT6366 clock buffer child of the mt6397 MFD. The MT6685
# and MT6687 PMIC drivers are absent from this board's boot ramdisk.
CLKBUF_DEFINES = ["MTK_CLKBUF_MT6397_ONLY"] if _X6833B else []

# The X6833B camera and all five VCM instances use the same timer provider.
TRANCAM_DEFINES = ["MTK_TRANCAM_PROFILE"] if _X6833B else []
TRANCAM_DEPS = [
    "//kernel_device_modules-{}/drivers/misc/transsion/camera:trancam_driver_elapsedtime".format(kernel_version),
] if _X6833B else []

# Keep the additional X6833B charging operations private to this class build.
TRAN_CHARGER_DEFINES = ["X6833B_TRAN_CHARGER"] if _X6833B else []
TRAN_CHARGER_SRCS = ["charger_transsion.c"] if _X6833B else []

# The X6833B firmware supplies packed capacities through CPUHVFS CSRAM.
LEGACY_EAS_DEFINES = ["MT6789_LEGACY_EAS"] if _X6833B else []
LEGACY_EAS_SRCS = ["sugov/mt6789_capacity.c"] if _X6833B else []
LEGACY_POWER_SRCS = ["mtk_energy_model/v1/mt6789_leakage.c" if _X6833B else "mtk_energy_model/v1/static_power.c"]
