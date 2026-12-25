#!/usr/bin/env bash
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
out=$(realpath -m -- "${1:?usage: check-dt.sh OUTPUT_DIR [STOCK_BASE_DTB [STOCK_RUNNING_DTB]]}")
stock=${2:-}
running=${3:-}
bsp=$root/kernel_device_modules-6.12
dts=$bsp/arch/arm64/boot/dts
mkdir -p "$out"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

compile() {
    "${DTS_CPP:-clang}" -E -P -nostdinc -undef -x assembler-with-cpp \
        -I "$dts" -I "$bsp/include" -I "$root/include" "$dts/mediatek/$1.dts" \
        -o "$tmp/$1.dts"
    dtc -q -q -@ -I dts -O dtb -o "$out/$2" "$tmp/$1.dts"
}
compile mt6789 mt6789.dtb
compile x6833b_dtbo x6833b.dtbo
fdtoverlay -i "$out/mt6789.dtb" -o "$out/mt6789-x6833b-merged.dtb" "$out/x6833b.dtbo"

merged=$out/mt6789-x6833b-merged.dtb
[[ $(fdtget "$merged" / model-external-name) == 'Infinix X6833B' ]]
odm=$(fdtget "$merged" /__symbols__ odm)
i2c=$(fdtget "$merged" /__symbols__ i2c9)
gauge=$(fdtget "$merged" /__symbols__ mtk_gauge)
[[ $(fdtget "$merged" "$odm/flashlight" compatible) == mediatek,flashlight_core ]]
[[ $(fdtget "$merged" "$odm/flashlights_aw36515" status) == okay ]]
[[ $(fdtget -t x "$merged" "$i2c/strobe_main@63" reg) == 63 ]]
[[ $(fdtget -t x "$merged" "$gauge" ACTIVE_TABLE) == 5 ]]
ufs=/soc/ufshci@11270000

phandle() {
    local node
    node=$(fdtget "$1" /__symbols__ "$2") || return
    fdtget -t x "$1" "$node" phandle
}

check_ufs() {
    local dtb=$1 infra top reset vemc
    infra=$(phandle "$dtb" infracfg_ao_clk)
    top=$(phandle "$dtb" topckgen_clk)
    reset=$(phandle "$dtb" infracfg_rst)
    vemc=$(fdtget "$dtb" /__symbols__ mt6358_vemc_reg)
    [[ $(fdtget -d okay "$dtb" "$ufs" status) == okay ]]
    [[ $(fdtget "$dtb" "$ufs" compatible) == mediatek,mt8183-ufshci ]]
    [[ $(fdtget -t x "$dtb" "$ufs" reg) == '0 11270000 0 2300' ]]
    [[ $(fdtget -t x "$dtb" "$ufs" interrupts) == '0 89 4 0' ]]
    [[ $(fdtget "$dtb" "$ufs" clock-names) == 'ufs ufs_mp unipro_tick unipro_sys ufs_aes ufs_ck' ]]
    [[ $(fdtget -t x "$dtb" "$ufs" clocks) == "$infra 2f $infra 2b $infra 2a $infra 29 $infra 30 $top 27" ]]
    [[ $(fdtget "$dtb" "$ufs" reset-names) == 'hci_rst unipro_rst crypto_rst' ]]
    [[ $(fdtget -t x "$dtb" "$ufs" resets) == "$reset 1 $reset 2 $reset 3" ]]
    [[ $(fdtget -t x "$dtb" "$ufs" vcc-supply) == "$(phandle "$dtb" mt6358_vemc_reg)" ]]
    [[ $(fdtget "$dtb" "$vemc" regulator-name) == vemc ]]
    [[ $(fdtget -t u "$dtb" "$vemc" regulator-min-microvolt) == 2900000 ]]
    [[ $(fdtget -t u "$dtb" "$vemc" regulator-max-microvolt) == 3300000 ]]
    fdtget "$dtb" "$vemc" regulator-always-on >/dev/null
}

check_storage_hosts() {
    local dtb=$1
    [[ $(fdtget "$dtb" /soc/mmc@11230000 status) == disabled ]]
    [[ $(fdtget "$dtb" /soc/mmc@11240000 status) == okay ]]
}

check_ufs "$merged"
check_storage_hosts "$merged"
if [[ -n $stock ]]; then
    python3 "$root/x6833b/gauge-source.py" "$stock" > "$tmp/stock-gauge.dtsi"
    cmp "$tmp/stock-gauge.dtsi" "$dts/mediatek/x6833b_gauge.dtsi"
    check_ufs "$stock"
fi
if [[ -n $running ]]; then
    check_ufs "$running"
    check_storage_hosts "$running"
fi
echo 'X6833B overlay, fuel gauge, and UFS and MMC bindings validated.'
