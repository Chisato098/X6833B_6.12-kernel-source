#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
out=$(realpath -m -- "${1:?usage: build-development.sh KERNEL_OUT DIST [MODULES_SOURCE]}")
dist=$(realpath -m -- "${2:?missing DIST}")
modules=${3:-}
[[ $out != "$root" && $dist != "$root" && $out != "$dist" ]]
for path in "$root" "$out" "$dist"; do
    [[ $path != *[[:space:]]* ]] || { echo "Kbuild path contains whitespace: $path" >&2; exit 1; }
done
if [[ -n $modules ]]; then
    modules=$(realpath -e -- "$modules")
    test -f "$modules/scripts/build_x6833b_modules.sh"
fi

cd "$root"
export ARCH=arm64 LLVM=${LLVM:-1}
export KBUILD_BUILD_USER=x6833b KBUILD_BUILD_HOST=github-actions
export KBUILD_BUILD_TIMESTAMP="$(git show -s --format=%cD HEAD)"
mkdir -p "$out" "$dist"
"$root/x6833b/check-dt.sh" "$dist/device-tree"
make O="$out" gki_defconfig
scripts/kconfig/merge_config.sh -m -O "$out" "$out/.config" arch/arm64/configs/x6833b_ci.fragment
make O="$out" olddefconfig
for value in 'CONFIG_ARM64=y' 'CONFIG_MODULES=y' 'CONFIG_MODVERSIONS=y' \
    'CONFIG_MODULE_SIG_ALL=y' 'CONFIG_GENKSYMS=y' 'CONFIG_CPU_FREQ_GOV_REFLEX=y' \
    '# CONFIG_KSU is not set'; do
    grep -Fxq "$value" "$out/.config" || { echo "Missing config: $value" >&2; exit 1; }
done
make -j"${JOBS:-$(nproc)}" O="$out" Image.gz modules

cp "$out/arch/arm64/boot/Image.gz" "$dist/"
cp "$out/.config" "$dist/kernel.config"
cp "$out/Module.symvers" "$dist/kernel.Module.symvers"
cp "$out/include/config/kernel.release" "$dist/"
if [[ -n $modules ]]; then
    "$modules/scripts/build_x6833b_modules.sh" "$root" "$out" "$dist/modules"
    cp "$out/certs/signing_key.x509" "$dist/module-cert.x509"
fi

{
    echo 'Development build for Infinix X6833B (MT6789). It contains no flashable images.'
    echo 'This build does not include a complete set of X6833B boot and vendor modules.'
    printf 'Kernel source: %s\n' "$(git rev-parse HEAD)"
    if [[ -n $modules ]]; then
        printf 'Board modules source: %s\n' "$(git -C "$modules" rev-parse HEAD)"
    fi
} > "$dist/BUILD-STATUS.txt"
