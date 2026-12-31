#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0
# Diagnostic kernel only. Reuse the BSP's public certificate and existing modules.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
bsp=$(realpath -e "${1:?usage: build-permissive.sh BSP KLEAF OUT}")
pre=$(realpath -e "${2:?missing Kleaf workspace}/prebuilts")
out=$(realpath -m "${3:?missing dedicated build directory}")
[[ $out != "$root" && $out != "$bsp" && $out != *[[:space:]]* ]]
bsp_release=$(cat "$bsp/kernel.release")
[[ $bsp_release == 6.12.121-android16-7-4k-x6833b-bsp ]]
release=${bsp_release%-7-4k-x6833b-bsp}-fontain-prjkt
(
    cd "$bsp"
    sha256sum --check <<'SUMS'
1870a01183f6e7a383e6c0d6a010e30a6757ecd81ba67ee1ddb4fd84f7f4f343  kernel.config
0982a089bc4201d01f76b41d709fe5045a281fb4631cf0ab16a57b576539dc66  module-cert.x509
eb16214f1553d260c06d4e768d74ef90dd7fe966830bb9eb6f566f567bfe2e0d  vmlinux.symvers
SUMS
)
if [[ -d $out && ! -f $out/.x6833b-diagnostic && -n $(ls -A "$out") ]]; then
    echo "Use a separate empty build directory" >&2
    exit 1
fi
mkdir -p "$out/certs"
touch "$out/.x6833b-diagnostic"
clang=$pre/clang/host/linux-x86/clang-r536225
rust=$pre/rust/linux-x86/1.82.0.p2
tools=$pre/kernel-build-tools/linux-x86
export PATH="$clang/bin:$rust/bin:$pre/clang-tools/linux-x86/bin:$tools/bin:$PATH"
export LIBCLANG_PATH="$clang/lib" RUST_LIB_SRC="$rust/lib/rustlib/src/rust/library"
export ARCH=arm64 LLVM=1 KBUILD_GENDWARFKSYMS_STABLE=1
# Match Kleaf's crate disambiguators, including the exported Rust symbols.
export RUSTC_FORCE_RUSTC_VERSION=rustc-android
export KRUSTFLAGS="--remap-path-prefix=$root=/proc/self/cwd/common --remap-path-prefix=$pre=/proc/self/cwd/prebuilts"
export KCFLAGS=-D__ANDROID_COMMON_KERNEL__ CLANG_AUTOFDO_PROFILE="$root/gki/aarch64/afdo/kernel.afdo"
# Keep the two version banner array sizes in the BSP's base BTF while
# identifying this build separately from Kleaf's production builds.
export KBUILD_BUILD_USER=x6833b KBUILD_BUILD_HOST=sel-debug
epoch=${SOURCE_DATE_EPOCH:-$(git show -s --format=%ct HEAD)}
KBUILD_BUILD_VERSION=$(date -u -d "@$epoch" '+%j')
KBUILD_BUILD_TIMESTAMP=$(LC_ALL=C date -u -d "@$epoch" '+%a %b %e %T UTC %Y')
export KBUILD_BUILD_TIMESTAMP KBUILD_BUILD_VERSION
args=(O="$out" -j"${JOBS:-$(nproc)}" KERNELRELEASE="$release"
      "HOSTLDLIBS_gendwarfksyms=-L$tools/lib64 -Wl,-rpath,$tools/lib64 -ldw -lelf -lz")
openssl x509 -inform DER -in "$bsp/module-cert.x509" -out "$out/certs/x6833b-bsp.pem"
python3 - "$out" <<'PY'
from pathlib import Path
import re, runpy, sys

out = Path(sys.argv[1])
build = Path('BUILD.bazel').read_text()
group = build.split('name = "aarch64_additional_kmi_symbol_lists",', 1)[1].split(']', 1)[0]
paths = re.findall(r'"(gki/aarch64/symbols/\w+)"', group)
if not {'gki/aarch64/symbols/mtk', 'gki/aarch64/symbols/transsion'}.issubset(paths):
    raise ValueError('missing board KMI lists')
symbols = set()
for path in ['gki/aarch64/symbols/base', *paths]:
    for line in Path(path).read_text().splitlines():
        name = line.partition('#')[0].strip()
        if name and not name.startswith('['):
            if not re.fullmatch(r'\w+', name):
                raise ValueError(f'{path}: unexpected symbol {name!r}')
            symbols.add(name)
(out / 'abi_symbollist.raw').write_text('\n'.join(sorted(symbols)) + '\n')
protected = runpy.run_path('modules.bzl')['get_gki_protected_modules_list']('arm64')
(out / 'protected_module_names_list').write_text('\n'.join(m.removesuffix('.ko') for m in protected) + '\n')
PY
cp "$bsp/kernel.config" "$out/.config"
scripts/config --file "$out/.config" -e SECURITY_SELINUX_X6833B_PERMISSIVE \
    --set-str MODULE_SIG_KEY certs/x6833b-bsp.pem
make "${args[@]}" olddefconfig
diff -u <(sed -e '/^CONFIG_MODULE_SIG_KEY=/d' "$bsp/kernel.config") \
    <(sed -e '/^CONFIG_MODULE_SIG_KEY=/d' -e '/^CONFIG_SECURITY_SELINUX_X6833B_PERMISSIVE=y$/d' "$out/.config")
grep -Fxq CONFIG_SECURITY_SELINUX_X6833B_PERMISSIVE=y "$out/.config"
make "${args[@]}" kernel/module/version.o
grep -Fx "#SYMVER module_layout $(awk '$2 == "module_layout" { print $1 }' "$bsp/vmlinux.symvers")" \
    "$out/kernel/module/.version.o.cmd"
make "${args[@]}" Image.gz modules
cmp "$bsp/module-cert.x509" "$out/certs/signing_key.x509"
grep -Fxq "$release" "$out/include/config/kernel.release"
diff -u <(LC_ALL=C sort "$bsp/vmlinux.symvers") <(LC_ALL=C sort "$out/vmlinux.symvers")
