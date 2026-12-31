#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Public output: Image.gz only. Kleaf's working outputs remain in the workspace.
set -euo pipefail
src=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
usage() {
    echo 'Usage: bash build.sh --ws KLEAF_WORKSPACE [--out NEW_DIST] [--jobs N]'
    echo 'Use a prepared workspace with common or common-6.12 linked to this repo.'
}
die() { echo "ERROR: $*" >&2; exit 1; }
ws= out="$src/dist" jobs=${JOBS:-$(nproc)}
while (($#)); do
    case $1 in
        --help|-h) usage; exit 0 ;;
        --ws|--out|--jobs)
            (($# >= 2)) || die "missing value for $1"
            case $1 in --ws) ws=$2 ;; --out) out=$2 ;; --jobs) jobs=$2 ;; esac
            shift 2 ;;
        *) die "unknown argument: $1" ;;
    esac
done
[[ -n $ws && $jobs =~ ^[1-9][0-9]*$ ]] || { usage >&2; exit 1; }
ws=$(realpath -e -- "$ws")
out=$(realpath -m -- "$out")
[[ $ws != *[[:space:]]* && $out != *[[:space:]]* && $src != *[[:space:]]* ]] || die 'Kbuild paths must not contain whitespace'
[[ ! -e $out && ! -L $out ]] || die "output already exists: $out (choose a new --out)"
[[ -x $ws/tools/bazel ]] || die 'workspace has no tools/bazel'
subdir=
for name in common-6.12 common; do
    if [[ $(realpath -e -- "$ws/$name" 2>/dev/null || true) == "$src" ]]; then subdir=$name; break; fi
done
[[ -n $subdir ]] || die 'workspace common/common-6.12 must resolve to this kernel source'
startup=() args=(--config=stamp "--jobs=$jobs")
if [[ $subdir == common-6.12 ]]; then
    # Share the *same* base action/cache with the MediaTek workspace. This
    # avoids rebuilding GKI under another key or publishing an unmatched pair.
    startup=("--output_root=$ws/out/rs4/KLEAF_OBJ" "--output_base=$ws/out/rs4/KLEAF_OBJ/bazel/output_user_root/output_base")
    export KERNEL_VERSION=common-6.12 KERNEL_BUILD_VARIANT=ack
    export DEFCONFIG_OVERLAYS='entry_level.config x6833b_mt6789_overlay.config'
    export SUPPORT_PLATFORM=''
    args+=(--allow_yanked_versions=all --check_direct_dependencies=off --keep_going
        "--repo_manifest=$ws/kernel_device_modules-6.12/fake_manifest.xml"
        --experimental_writable_outputs --allow_ddk_unsafe_headers=1
        --workaround_btrfs_b292212788 --experimental_optimize_ddk_config_actions
        --//build/bazel_mgk_rules:kernel_version=6.12
        --user_ddk_unsafe_headers=//kernel_device_modules-6.12:mtk_use_gki_unsafe_headers
        --//build/kernel/kleaf:kmi_symbol_list_violations_check=true)
fi
cd "$ws"
tools/bazel "${startup[@]}" build "${args[@]}" "//$subdir:kernel_aarch64"
# Resolve bazel-bin with the same configuration/build settings as the build.
bin=$(tools/bazel "${startup[@]}" info "${args[@]}" bazel-bin)
image="$bin/$subdir/kernel_aarch64/Image.gz"
[[ -s $image ]] || die "missing kernel output: $image"
gzip -t -- "$image"
mkdir -p -- "$(dirname -- "$out")"
stage=$(mktemp -d "$(dirname -- "$out")/.kernel-dist.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
cp -- "$image" "$stage/Image.gz"
[[ ! -e $out && ! -L $out ]] || die "output appeared during build: $out"
mv -T -- "$stage" "$out"
trap - EXIT
echo "Kernel: $out/Image.gz"
sha256sum -- "$out/Image.gz"
