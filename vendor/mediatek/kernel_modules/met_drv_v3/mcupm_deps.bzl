# SPDX-License-Identifier: GPL-2.0-only
load("@mgk_info//:dict.bzl", "DEFCONFIG_OVERLAYS")
load("@mgk_info//:kernel_version.bzl", "kernel_version")

# MT6789 ships the v2 mcupm.ko. Feeding modpost both generations makes
# MET record a dependency on mcupm_v3, which is absent from this board.
MCUPM_DEPS = [
    "//kernel_device_modules-{}/drivers/misc/mediatek/mcupm/v2:mcupm".format(kernel_version),
] + ([] if "x6833b_mt6789_overlay.config" in DEFCONFIG_OVERLAYS.split(" ") else [
    "//kernel_device_modules-{}/drivers/misc/mediatek/mcupm/v3:mcupm".format(kernel_version),
])
