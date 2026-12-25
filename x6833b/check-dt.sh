#!/usr/bin/env bash
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
out=$(realpath -m -- "${1:?usage: check-dt.sh OUTPUT_DIR [STOCK_BASE_DTB]}")
stock=${2:-}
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
[[ $(fdtget "$merged" "$ufs" compatible) == mediatek,mt8183-ufshci ]]
[[ $(fdtget "$merged" "$ufs" clock-names) == 'ufs ufs_mp unipro_tick unipro_sys ufs_aes ufs_ck' ]]
[[ $(fdtget "$merged" "$ufs" reset-names) == 'hci_rst unipro_rst crypto_rst' ]]
fdtget "$merged" "$ufs" vcc-supply >/dev/null
if [[ -n $stock ]]; then
    python3 "$root/x6833b/gauge-source.py" "$stock" > "$tmp/stock-gauge.dtsi"
    cmp "$tmp/stock-gauge.dtsi" "$dts/mediatek/x6833b_gauge.dtsi"
    for property in compatible clock-names reset-names; do
        [[ $(fdtget "$merged" "$ufs" "$property") == "$(fdtget "$stock" "$ufs" "$property")" ]]
    done
fi
echo 'X6833B development overlay applied to the 6.12 MT6789 base DTB.'
