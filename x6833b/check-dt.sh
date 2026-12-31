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
mmqos=$(fdtget "$merged" /__symbols__ mmqos)
[[ $mmqos == /soc/interconnect ]]
for prop in '#interconnect-cells' '#mtk-interconnect-cells'; do
    [[ $(fdtget -tu "$merged" "$mmqos" "$prop") == 1 ]]
done
odm=$(fdtget "$merged" /__symbols__ odm)
i2c=$(fdtget "$merged" /__symbols__ i2c9)
gauge=$(fdtget "$merged" /__symbols__ mtk_gauge)
[[ $(fdtget "$merged" "$odm/flashlight" compatible) == mediatek,flashlight_core ]]
[[ $(fdtget "$merged" "$odm/flashlight" status) == disabled ]]
[[ $(fdtget "$merged" /flashlight_core compatible) == mediatek,flashlight_core ]]
[[ $(fdtget -d okay "$merged" /flashlight_core status) == okay ]]
for key in sspm-res-ram sspm_res_ram; do
    sep=${key:4:1}
    [[ $(fdtget -tx "$merged" /sspm@10400000 "${key}${sep}start") == 0 ]]
    [[ $(fdtget -tx "$merged" /sspm@10400000 "${key}${sep}size") == 110000 ]]
done
[[ $(fdtget "$merged" "$odm/flashlights_aw36515" status) == okay ]]
[[ $(fdtget -t x "$merged" "$i2c/strobe_main@63" reg) == 63 ]]
[[ $(fdtget -t x "$merged" "$gauge" active-table) == 5 ]]
ufs=/soc/ufshci@11270000

phandle() {
    local node
    node=$(fdtget "$1" /__symbols__ "$2") || return
    fdtget -t x "$1" "$node" phandle
}

check_ufs() {
    local dtb=$1 infra top reset vemc rst_node pwrap pmic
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
    rst_node=$(fdtget "$dtb" /__symbols__ infracfg_rst)
    [[ $(fdtget "$dtb" "$rst_node" compatible) == ti,syscon-reset ]]
    [[ $(fdtget -t x "$dtb" "$rst_node" ti,reset-bits) == '120 0 124 0 0 0 1c 130 f 134 f 0 0 1c 140 7 144 7 0 0 1c 150 15 154 15 0 0 1c' ]]
    pwrap=$(fdtget "$dtb" /__symbols__ pwrap)
    pmic=$(fdtget "$dtb" /__symbols__ pmic)
    [[ $(fdtget "$dtb" "$pwrap" compatible) == mediatek,mt6789-pwrap ]]
    [[ $(fdtget -t x "$dtb" "$pwrap" clocks) == "$infra 1 $infra 0 $top 18 $top 88" ]]
    [[ $(fdtget "$dtb" "$pmic" compatible) == mediatek,mt6366 ]]
    [[ $(fdtget -t x "$dtb" "$pmic" interrupt-parent) == "$(phandle "$dtb" pio)" ]]
    [[ $(fdtget -t u "$dtb" "$pmic" interrupts) == '137 4 137 0' ]]
    [[ $vemc == "$pmic/"* ]]
    [[ $(fdtget "$dtb" "${vemc%/*}" compatible) == mediatek,mt6358-regulator ]]
    [[ $(fdtget -t x "$dtb" "$ufs" vcc-supply) == "$(phandle "$dtb" mt6358_vemc_reg)" ]]
    [[ $(fdtget "$dtb" "$vemc" regulator-name) == vemc ]]
    [[ $(fdtget -t u "$dtb" "$vemc" regulator-min-microvolt) == 2900000 ]]
    [[ $(fdtget -t u "$dtb" "$vemc" regulator-max-microvolt) == 3300000 ]]
    [[ $(fdtget -t u "$dtb" "$vemc" regulator-enable-ramp-delay) == 60 ]]
    fdtget "$dtb" "$vemc" regulator-always-on >/dev/null
}

check_storage_hosts() {
    local dtb=$1 sd=/soc/mmc@11240000 pio
    pio=$(fdtget -t x "$dtb" /soc/pinctrl phandle)
    [[ $(fdtget "$dtb" /soc/mmc@11230000 status) == disabled ]]
    [[ $(fdtget "$dtb" "$sd" status) == okay ]]
    [[ $(fdtget -t x "$dtb" "$sd" cd-gpios) == "$pio 7 0" ]] || {
        echo "$dtb: expected active-high GPIO7 for SD card detect" >&2
        return 1
    }
    if fdtget "$dtb" "$sd" cd-inverted >/dev/null 2>&1; then
        echo "$dtb: unexpected cd-inverted on the SD host" >&2
        return 1
    fi
}

check_mobicore() {
    local dtb=$1 node=/soc/mobicore gic parent
    [[ $(fdtget "$dtb" "$node" compatible) == trustonic,mobicore ]]
    [[ $(fdtget -d okay "$dtb" "$node" status) == okay ]]
    # The 510 driver reads a u32; a boolean or a single byte is insufficient.
    [[ $(fdtget -t bx -d missing "$dtb" "$node" trustonic,real-drv) == '0 0 0 1' ]] || {
        echo "$dtb: expected one trustonic,real-drv cell set to 1" >&2
        return 1
    }
    gic=$(fdtget "$dtb" /__symbols__ gic)
    parent=$(fdtget -t x "$dtb" / interrupt-parent)
    parent=$(fdtget -t x -d "$parent" "$dtb" /soc interrupt-parent)
    parent=$(fdtget -t x -d "$parent" "$dtb" "$node" interrupt-parent)
    [[ $parent == "$(phandle "$dtb" gic)" ]]
    [[ $(fdtget "$dtb" "$gic" compatible) == arm,gic-v3 ]]
    fdtget "$dtb" "$gic" interrupt-controller >/dev/null
    [[ $(fdtget -t u "$dtb" "$gic" '#interrupt-cells') == 4 ]]
    [[ $(fdtget -t x "$dtb" "$node" interrupts) == '0 73 1 0' ]]
    if fdtget "$dtb" "$node" interrupts-extended >/dev/null 2>&1; then
        echo "$dtb: unexpected MobiCore IRQ override" >&2
        return 1
    fi
}

check_peripherals() {
    local dtb=$1 variant=$2 pio nfc irq spi dsi first other bias gate leds pwm target node
    local label pin name i ep1 ep2 state
    pio=$(phandle "$dtb" pio)
    nfc=/soc/i2c@11015000/nfc_nxp@28
    irq=$nfc
    spi=/soc/spi1@11010000/touch@0
    dsi=/soc/dsi@14013000
    first=$dsi/panel1@0
    other=$dsi/panel2@1
    bias=/soc/i2c@1101a000/i2c_lcd_bias@3e
    gate=/soc/i2c@1101a000/gate_ic@11
    leds=$(fdtget "$dtb" /__symbols__ mtk_leds)
    pwm=$(phandle "$dtb" disp_pwm)
    if [[ $variant == running ]]; then
        # V908 describes the IRQ separately and names channel 1 panel2@0.
        irq=${nfc%/*}/irq_nfc
        other=$dsi/panel2@0
    fi

    expect() {
        local actual
        actual=$(fdtget -t "$3" "$dtb" "$1" "$2")
        if [[ $actual != "$4" ]]; then
            echo "$variant: $1 $2: expected '$4', got '$actual'" >&2
            return 1
        fi
    }

    for node in "${nfc%/*}" "${bias%/*}" /soc/i2c@11eb3000; do
        expect "$node" clock-frequency u 400000
    done
    for node in "${bias%/*}" /soc/i2c@11eb3000; do
        fdtget "$dtb" "$node" mediatek,use-open-drain >/dev/null
    done
    expect "$nfc" compatible s nxp,pn544
    expect "$nfc" reg x 28
    expect "$nfc" nxp,pn544-irq x "$pio 1 0"
    expect "$nfc" nxp,pn544-ven x "$pio 2c 0"
    expect "$nfc" nxp,pn544-fw-dwnld x "$pio a 0"
    expect "$irq" interrupt-parent x "$pio"
    expect "$irq" interrupts u '1 4'

    if [[ $variant == running ]]; then
        expect "$spi" compatible s 'novatek,NVT-ts-spi tchip,ilitek'
    else
        expect "$spi" compatible s infinix,x6833b-nvt
        expect "$spi" panel x "$(fdtget -t x "$dtb" "$first" phandle)"
        expect "$spi" interrupt-parent x "$pio"
        expect "$spi" interrupts u '9 2'
    fi
    expect "$spi" reg u 0
    expect "$spi" spi-max-frequency u 8000000
    expect "$spi" novatek,swrst-n8-addr x 3f0fe
    expect "$spi" novatek,spi-rd-fast-addr x 3f310
    for name in novatek touch; do
        expect "$spi" "$name,reset-gpio" x "$pio 98 0"
        expect "$spi" "$name,irq-gpio" x "$pio 9 0"
    done
    expect /touch interrupt-parent x "$pio"
    expect /touch interrupts u '9 2'
    expect /soc/dsi_te interrupt-parent x "$pio"
    expect /soc/dsi_te interrupts u '83 1'
    expect "$gate" compatible s mediatek,gate-ic-i2c
    expect "$gate" reg x 11
    expect "$gate" id u 6
    expect "$gate" gate-power-gpios x "$pio c 0"
    if [[ $variant == running ]]; then
        expect "$bias" compatible s mediatek,i2c_lcd_bias
    else
        expect "$bias" compatible s infinix,x6833b-lcd-bias
    fi
    expect "$bias" reg x 3e
    expect "$leds" compatible s mediatek,pwm-leds
    expect "$leds/backlight" pwms x "$pwm 0 99d9"
    expect "$leds/backlight" pwm-names s lcd-backlight
    expect "$leds/backlight" max-brightness u 4095
    expect "$leds/backlight" max-hw-brightness u 4095
    expect "$first" compatible s nt36672e,fhdp,dsi,vdo,hx,hx,120hz,x6833b
    expect "$first" reg u 0
    expect "$other" compatible s ili7807s,fhdp,dsi,vdo,txd,boe,120hz,x6833b
    expect "$other" reg u 1
    for node in "$first" "$other"; do
        expect "$node" reset-gpios x "$pio 55 0"
        expect "$node" bias-gpios x "$pio 37 0 $pio 38 0 $pio 36 0"
    done
    ep1=$dsi/ports/port/endpoint
    ep2=$first/port/endpoint
    expect "$ep1" remote-endpoint x "$(fdtget -t x "$dtb" "$ep2" phandle)"
    expect "$ep2" remote-endpoint x "$(fdtget -t x "$dtb" "$ep1" phandle)"

    i=0
    for name in lcm_rst_out{0,1}_gpio lcd_bias_enp{0,1}_gpio lcd_bias_enn{0,1}_gpio; do
        ((++i))
        case "$name" in
            lcm_rst*) pin=5500 ;;
            lcd_bias_enp*) pin=3700 ;;
            lcd_bias_enn*) pin=3800 ;;
        esac
        node="$(fdtget "$dtb" /__symbols__ pio)/$name"
        expect "$node/pins_cmd_dat" pinmux x "$pin"
        if ((i % 2)); then state=output-low; else state=output-high; fi
        fdtget "$dtb" "$node/pins_cmd_dat" "$state" >/dev/null
        target=$(fdtget -t x "$dtb" "$node" phandle)
        for label in mtkfb dispsys_config; do
            expect "$(fdtget "$dtb" /__symbols__ "$label")" "pinctrl-$i" x "$target"
        done
    done
    if [[ $variant == merged ]]; then
        expect "$spi" firmware-name s novatek_ts_fw.bin
        for node in "$first" "$other"; do
            expect "$node" infinix,lcd-bias x "$(fdtget -t x "$dtb" "$bias" phandle)"
        done
        for node in "$nfc" "$spi" /touch "$first" "$other" "$bias" "$leds" /soc/dsi_te; do
            expect "$node" status s disabled
        done
    fi
}

check_ufs "$merged"
check_storage_hosts "$merged"
check_mobicore "$merged"
check_peripherals "$merged" merged
if [[ -n $stock ]]; then
    python3 "$root/x6833b/gauge-source.py" "$stock" > "$tmp/stock-gauge.dtsi"
    cmp "$tmp/stock-gauge.dtsi" "$dts/mediatek/x6833b_gauge.dtsi"
    python3 "$root/x6833b/gauge-source.py" "$stock" --check "$merged"
    check_ufs "$stock"
    check_mobicore "$stock"
fi
if [[ -n $running ]]; then
    check_ufs "$running"
    check_storage_hosts "$running"
    check_mobicore "$running"
    check_peripherals "$running" running
fi
echo 'X6833B overlay, fuel gauge, storage, MobiCore, panel, backlight, touch and NFC bindings validated.'
