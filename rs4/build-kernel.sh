#!/usr/bin/env bash
# rs4/build-kernel.sh -- build the itel RS4 (S666LN) 6.12 LTS vanilla kernel from THIS repository
# (kernel_itel_S666LN, branch seventeen), with no other kernel source involved.
#
#   rs4/build-kernel.sh --ws <kleaf workspace> [--clang <dir>] [--jobs N] [--out <dir>] [--ref <vmlinux.symvers>]
#
#   --ws     a Kleaf workspace: `repo init -u https://android.googlesource.com/kernel/manifest
#            -b common-android16-6.12-lts` (manifest cd0692ac) + `repo sync`. Its own `common` is NOT built:
#            for the duration of the build `<ws>/common` is a symlink to this tree (the original is moved
#            aside and put back on exit, also on failure).
#   --clang  Neutron clang 06092026 + libc++ (Kleaf's --user_clang_toolchain); default: Kleaf's own clang.
#            The released kernels use Neutron.
#   --ref    a vmlinux.symvers to prove against: every exported symbol's CRC must be equal
#            (device_itel_S666LN-kernel prebuilt/vmlinux.symvers = the shipped kernel).
#   --out    where the outputs go (default: <this tree>/out/rs4-kernel)
#
# What it builds is exactly the shipped recipe: //common:kernel_aarch64 = gki_defconfig + rs4_vanilla_defconfig
# (wired in BUILD.bazel as a post_defconfig_fragment) + the brand (LOCALVERSION, builder), --config=stamp,
# KBUILD_GENDWARFKSYMS_STABLE=1. Transient edits (brand, the fragment file, CONFIG_RUST_INLINE_HELPERS off with a
# custom clang) are restored from copies on exit; nothing else in the tree is touched.
set -euo pipefail
SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
die() { echo "ERROR: $*" >&2; exit 1; }
say() { echo "== $*"; }

WS=""; CLANG=""; JOBS=""; OUT="$SRC/out/rs4-kernel"; REF=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --ws) WS="$2"; shift ;; --clang) CLANG="$2"; shift ;; --jobs) JOBS="$2"; shift ;;
    --out) OUT="$2"; shift ;; --ref) REF="$2"; shift ;; *) die "unknown argument: $1" ;;
  esac; shift
done
[[ -n "$WS" ]] || die "usage: rs4/build-kernel.sh --ws <kleaf workspace> [--clang <dir>] [--jobs N] [--out <dir>] [--ref <symvers>]"
WS="$(readlink -f "$WS")"
[[ -x "$WS/tools/bazel" ]] || die "$WS is not a Kleaf workspace (no tools/bazel)"
[[ -f "$SRC/Makefile" && -f "$SRC/rs4_vanilla_defconfig" ]] || die "$SRC is not kernel_itel_S666LN"
grep -q 'post_defconfig_fragments = \["rs4_vanilla_defconfig"\]' "$SRC/BUILD.bazel" \
  || die "BUILD.bazel does not wire rs4_vanilla_defconfig into kernel_aarch64"
if [[ -n "$CLANG" ]]; then
  CLANG="$(readlink -f "$CLANG")"
  for t in bin/clang bin/ld.lld; do [[ -x "$CLANG/$t" ]] || die "--clang $CLANG has no $t"; done
  [[ -d "$CLANG/include/c++/v1" ]] || die "--clang $CLANG has no libc++ headers (Kleaf builds its host tools with -stdlib=libc++)"
fi
[[ -z "$REF" || -f "$REF" ]] || die "--ref $REF not found"

# ── brand (device.conf of itel-rs4-kernel) ─────────────────────────────────
RELEASE_TAG="RoryKernel-$(git -C "$SRC" rev-parse --short=8 HEAD 2>/dev/null || echo local)"; KB_USER="eronesoul"; KB_HOST="ServerHive"
VER="$(awk -F' = ' '/^VERSION/{v=$2}/^PATCHLEVEL/{p=$2}/^SUBLEVEL/{s=$2} END{print v"."p"."s}' "$SRC/Makefile")"
EXPECT_REL="$VER-$RELEASE_TAG"

# ── transient edits, restored from copies on exit ──────────────────────────
SLV="$SRC/scripts/setlocalversion"; MCH="$SRC/scripts/mkcompile_h"; GKIDEF="$SRC/arch/arm64/configs/gki_defconfig"
FRAG="$SRC/rs4_brand_defconfig"
BK="$(mktemp -d)"; cp -p "$SLV" "$MCH" "$GKIDEF" "$BK/"
MOVED=""
restore() {
  local rc=$?
  cp -p "$BK/setlocalversion" "$SLV"; cp -p "$BK/mkcompile_h" "$MCH"; cp -p "$BK/gki_defconfig" "$GKIDEF"
  rm -f "$FRAG"; rm -rf "$BK"
  if [[ -n "$MOVED" ]]; then rm -f "$WS/common"; [[ -e "$MOVED" ]] && mv "$MOVED" "$WS/common"; fi
  exit $rc
}
trap restore EXIT

say "source  : $SRC ($(git -C "$SRC" rev-parse --short HEAD 2>/dev/null || echo no-git)) Linux $VER"
say "expect  : $EXPECT_REL (${KB_USER}@${KB_HOST})"
sed -i 's|^echo "${KERNELVERSION}${file_localversion}${config_localversion}${LOCALVERSION}${scm_version}"$|file_localversion=""\t# [brand] rs4/build-kernel.sh\necho "${KERNELVERSION}${file_localversion}${config_localversion}${LOCALVERSION}${scm_version}"|' "$SLV"
grep -q '^file_localversion=""	# \[brand\]' "$SLV" || die "setlocalversion did not take the brand edit (its final echo changed upstream)"
sed -i "/^LD=\\\$3\$/a KBUILD_BUILD_USER=\"$KB_USER\"\t# [brand] rs4/build-kernel.sh\nKBUILD_BUILD_HOST=\"$KB_HOST\"\t# [brand] rs4/build-kernel.sh" "$MCH"
grep -q "^KBUILD_BUILD_HOST=\"$KB_HOST\"" "$MCH" || die "mkcompile_h did not take the brand edit (its 'LD=\$3' line changed)"
printf 'CONFIG_LOCALVERSION="-%s"\n# CONFIG_LOCALVERSION_AUTO is not set\n' "$RELEASE_TAG" > "$FRAG"
BAZEL_ARGS=(--config=stamp --action_env=KBUILD_GENDWARFKSYMS_STABLE=1 "--defconfig_fragment=//common:rs4_brand_defconfig")
[[ -n "$JOBS" ]] && BAZEL_ARGS+=("--jobs=$JOBS")
if [[ -n "$CLANG" ]]; then
  BAZEL_ARGS+=("--user_clang_toolchain=$CLANG")
  # rustc's LLVM differs from a custom clang's: Rust inline helpers would not link (as itel-rs4-kernel build.sh)
  sed -i '/^CONFIG_RUST_INLINE_HELPERS=y$/d' "$GKIDEF"
fi

# ── this tree becomes <ws>/common ───────────────────────────────────────────
if [[ "$(readlink -f "$WS/common")" != "$SRC" ]]; then
  [[ -e "$WS/common" || -L "$WS/common" ]] && { MOVED="$WS/common.rs4-moved-$$"; mv "$WS/common" "$MOVED"; }
  [[ -n "$MOVED" ]] || MOVED="$WS/common.rs4-none-$$"   # restore() then just removes the link
  ln -s "$SRC" "$WS/common"
fi
say "build   : //common:kernel_aarch64 ${BAZEL_ARGS[*]}"
( cd "$WS" && ./tools/bazel build "${BAZEL_ARGS[@]}" //common:kernel_aarch64 )

# ── collect + verify ────────────────────────────────────────────────────────
BIN="$WS/bazel-bin/common/kernel_aarch64"
mkdir -p "$OUT"
for f in Image Image.gz vmlinux.symvers System.map kernel_aarch64_dot_config; do
  p="$(find -L "$BIN" -maxdepth 2 -name "$f" -print -quit)"; [[ -n "$p" ]] || die "no $f under $BIN"; cp -fL "$p" "$OUT/"
done
mv -f "$OUT/kernel_aarch64_dot_config" "$OUT/kernel.config"
# Kleaf leaves each module twice: kernel_aarch64/unstripped/<m> (debug, UNSIGNED) and the signed, stripped copy in
# its source directory. A bare `find -quit` returned whichever the filesystem listed first (the unsigned one on the
# 12-14 rental), and MODULE_SIG_PROTECT refuses an unsigned zram/zsmalloc. Take the signed copy or stop.
for m in zram.ko zsmalloc.ko; do
  p="$(find -L "$BIN" -path "*/unstripped" -prune -o -name "$m" -print -quit)"
  [[ -n "$p" ]] || die "no signed $m under $BIN (outside unstripped/)"
  tail -c 28 "$p" | grep -q "~Module signature appended~" || die "$p is not signed"
  cp -fL "$p" "$OUT/"
done
BANNER="$(LC_ALL=C grep -aom1 'Linux version [^ ]* ([^)]*)' "$OUT/Image" || true)"
[[ "$BANNER" == "Linux version $EXPECT_REL (${KB_USER}@${KB_HOST})" ]] || die "Image banner '$BANNER', expected 'Linux version $EXPECT_REL (${KB_USER}@${KB_HOST})'"
say "banner  : $BANNER"
if [[ -n "$REF" ]]; then
  awk '{print $2, $1}' "$REF" | sort > "$OUT/.ref.crc"; awk '{print $2, $1}' "$OUT/vmlinux.symvers" | sort > "$OUT/.got.crc"
  n_ref=$(wc -l < "$OUT/.ref.crc"); n_got=$(wc -l < "$OUT/.got.crc")
  diff_n=$(comm -3 "$OUT/.ref.crc" "$OUT/.got.crc" | wc -l)
  say "symvers : ref $n_ref, built $n_got, differing lines $diff_n"
  [[ "$diff_n" -eq 0 ]] || { comm -3 "$OUT/.ref.crc" "$OUT/.got.crc" | head -20; die "exported-symbol CRCs differ from $REF"; }
  rm -f "$OUT/.ref.crc" "$OUT/.got.crc"
  say "PROOF   : every exported symbol's CRC equals the reference"
fi
( cd "$OUT" && sha256sum Image Image.gz vmlinux.symvers System.map kernel.config $(ls zram.ko zsmalloc.ko 2>/dev/null) > SHA256SUMS )
say "done    : $OUT"
