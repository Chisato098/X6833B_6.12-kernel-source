#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Isolated provider for the experimental charge policy; never stage it here.
set -eu
: "${LAB:?set LAB to a prepared remaining17 workspace}"
src=$(cd "$(dirname "$0")/.." && pwd)
v=$src/kernel_device_modules-6.12
p=$v/drivers/power/supply
m=$v/drivers/misc/mediatek
b=$LAB/work/x6833b-v3b/bsp
export KCFLAGS="-DX6833B_TRAN_GAUGE_CANDIDATE -DCONFIG_PMIC_LBAT_SERVICE_MODULE=1"
exec python3 -B "$src/x6833b/build-recovery-local.py" "$LAB/work/local-ddk/kernel" "$b" "${1:?new output directory}" \
    "$p"/{mtk_battery,mtk_battery_algo,mtk_battery_coulomb_service,mtk_battery_daemon,mtk_battery_interface,mt6358-gauge}.c \
    --module-name mt6358_battery --headers "$p"/{mtk_battery,mtk_battery_daemon,mtk_gauge,mtk_battery_table,rs4_battery_table,tran_gauge_sample}.h \
    --include-dir "$p" --include-dir "$m/include" --include-dir "$m/power_throttling" \
    --include-dir "$m/typec/tcpc/inc" --include-dir "$m/usb/usb20" --include-dir "$p/ufcs" --include-dir "$v/include" \
    --provider "$b/modules/pmic_lbat_service.ko" \
    --llvm-bin "$LAB/work/kleaf/prebuilts/clang/host/linux-x86/clang-r536225/bin" \
    --build-tools "$LAB/work/kleaf/prebuilts/kernel-build-tools/linux-x86" \
    --gendwarfksyms "$LAB/work/matching-host-tools-v2/gendwarfksyms"
