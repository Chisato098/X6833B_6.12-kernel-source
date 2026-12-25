#!/usr/bin/env bash
# rs4/setup-modules-ws.sh -- assemble the MediaTek mgk_64_k612 module workspace for THIS tree, from public parts only.
# No build. (Replaces the old recipe's Samsung SM-A175F kernel tarball workspace.)
#
#   rs4/setup-modules-ws.sh --kws <kleaf workspace of rs4/build-kernel.sh> --mws <new dir>
#                           [--kbuild <clone of https://android.googlesource.com/kernel/build>]
#
# MediaTek's layout has two levels (as in the SM-A175F drop): ROOT_DIR = <dir>/kernel, and the mgk_internal repository +
# the EXT_MODULES checks look at ROOT_DIR/../vendor/mediatek. So vendor/mediatek/kernel_modules exists at BOTH
# <dir>/vendor/ and <dir>/kernel/vendor/ (both -> this tree). Pass <dir>/kernel to rs4/build-modules.sh --mws.
#
# Layout made in <dir>/kernel (MediaTek's ROOT_DIR):
#   build/kernel              AOSP kernel/build 78aac6a9 + rs4/kleaf-78aac6a9-mtk.patch (= the Kleaf MediaTek's rules
#                             were written for; the --kws Kleaf, fb7c4743, is newer)
#   build/bazel_common_rules  AOSP platform/build/bazel_common_rules 9530bee (main-kernel-build-2024)
#   build/bazel_mgk_rules     -> this tree
#   prebuilts external bootable common-modules system test   hard-link copies from --kws (same filesystem)
#   system/tools/mkbootimg    hard-link copy of --kws tools/mkbootimg
#   MODULE.bazel WORKSPACE tools/bazel   links into build/bazel_mgk_rules and build/kernel, as MediaTek ships them
#   common-6.12               -> this tree (mgk "ack" mode: base kernel //common-6.12:kernel_aarch64)
#   kernel-6.12               ACK android16-6.12 1ad7be92b (6.12.38, KMI gen 5) + rs4/kernel-6.12-gen5-lists.patch: only its
#                             modules.bzl / symbol-list filegroups are read (which modules are GKI). Linking our 6.12.119
#                             tree here instead makes define_mgk declare fs/pstore/pstore_blk.ko twice (6.12.119 made it GKI).
#   kernel_device_modules-6.12, vendor/mediatek/kernel_modules -> this tree
#   out/rs4/KERNEL_OBJ/build.config   gen_build_config.py: mediatek-bazel_defconfig + entry_level + rs4_mt6789_overlay
set -euo pipefail
SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
die() { echo "ERROR: $*" >&2; exit 1; }
KWS=""; MWS=""; KBUILD=""
while [[ $# -gt 0 ]]; do
  case "$1" in --kws) KWS="$2"; shift ;; --mws) MWS="$2"; shift ;; --kbuild) KBUILD="$2"; shift ;; *) die "unknown: $1" ;; esac; shift
done
[[ -n "$KWS" && -n "$MWS" ]] || die "usage: --kws <kleaf ws> --mws <module ws> [--kbuild <kernel/build clone>]"
KWS="$(readlink -f "$KWS")"; [[ -d "$KWS/prebuilts" && -d "$KWS/external" ]] || die "$KWS has no prebuilts/external"
KLEAF_REF=78aac6a98de64ad67806a7ccdebae5c2fc2554a4
BCR_REF=9530bee133971f25758a2e1085755200999ca1bf
PATCH="$SRC/rs4/kleaf-78aac6a9-mtk.patch"; [[ -f "$PATCH" ]] || die "no $PATCH"
P5="$SRC/rs4/kernel-6.12-gen5-lists.patch"; [[ -f "$P5" ]] || die "no $P5"
ACK5=1ad7be92b3ed2e7d9c39f9b6d96bb91f1220c76d
mkdir -p "$MWS/kernel" "$MWS/vendor/mediatek"; MWS="$(readlink -f "$MWS")"
ln -sfn "$SRC/vendor/mediatek/kernel_modules" "$MWS/vendor/mediatek/kernel_modules"
if [[ ! -f "$MWS/ack-6.12.38/Makefile" ]]; then
  git init -q "$MWS/ack-6.12.38" && git -C "$MWS/ack-6.12.38" fetch -q --depth 1 https://android.googlesource.com/kernel/common "$ACK5"
  git -C "$MWS/ack-6.12.38" checkout -q FETCH_HEAD && git -C "$MWS/ack-6.12.38" apply "$P5"
fi
cd "$MWS/kernel"

if [[ ! -d build/kernel ]]; then
  if [[ -z "$KBUILD" ]]; then
    KBUILD="$MWS/.kernel-build.git"
    git init --bare -q "$KBUILD"
    git -C "$KBUILD" fetch -q --depth 1 https://android.googlesource.com/kernel/build "$KLEAF_REF"
  fi
  full=$(git -C "$KBUILD" rev-parse "${KLEAF_REF}^{commit}") || die "kernel/build $KLEAF_REF not in $KBUILD"
  mkdir -p build/kernel && git -C "$KBUILD" archive "$full" | tar -x -C build/kernel
  sed '/^#/d' "$PATCH" | patch -s -p1 -d build/kernel || die "kleaf patch failed"
fi
if [[ ! -d build/bazel_common_rules ]]; then
  git init -q build/bazel_common_rules
  git -C build/bazel_common_rules fetch -q --depth 1 https://android.googlesource.com/platform/build/bazel_common_rules "$BCR_REF"
  git -C build/bazel_common_rules checkout -q FETCH_HEAD
fi
for d in prebuilts external bootable common-modules system test; do
  [[ -e "$d" || ! -e "$KWS/$d" ]] || cp -al "$KWS/$d" "$d"
done
mkdir -p system/tools tools vendor/mediatek
[[ -e system/tools/mkbootimg ]] || cp -al "$KWS/tools/mkbootimg" system/tools/mkbootimg
ln -sfn "$SRC/build/bazel_mgk_rules" build/bazel_mgk_rules
ln -sfn build/bazel_mgk_rules/bzlmod/mgk.MODULE.bazel MODULE.bazel
ln -sfn build/bazel_mgk_rules/kleaf/bazel.WORKSPACE WORKSPACE
ln -sfn ../build/kernel/kleaf/bazel.sh tools/bazel
ln -sfn "$SRC" common-6.12
ln -sfn "$MWS/ack-6.12.38" kernel-6.12
ln -sfn "$SRC/kernel_device_modules-6.12" kernel_device_modules-6.12
ln -sfn "$SRC/vendor/mediatek/kernel_modules" vendor/mediatek/kernel_modules

if [[ " ${X6833B_BSP_OVERLAYS:-} " == *" x6833b_mt6789_overlay.config "* ]]; then
  bash "$SRC/rs4/x6833b-board.sh" "$MWS"
fi

mkdir -p out/rs4/KERNEL_OBJ
python3 kernel_device_modules-6.12/scripts/gen_build_config.py --kernel-defconfig mediatek-bazel_defconfig \
  --kernel-defconfig-overlays "${X6833B_BSP_OVERLAYS:-entry_level.config rs4_mt6789_overlay.config}" --kernel-build-config-overlays "" \
  -m user -o out/rs4/KERNEL_OBJ/build.config
echo "== module workspace ready: $MWS"
echo "   kleaf   $(cd build/kernel && ls kleaf/bazel.sh >/dev/null && echo "78aac6a9+mtk")  bazel_common_rules $(git -C build/bazel_common_rules rev-parse --short HEAD)"
echo "   build.config: $(wc -l < out/rs4/KERNEL_OBJ/build.config) lines"
