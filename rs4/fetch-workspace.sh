#!/usr/bin/env bash
# rs4/fetch-workspace.sh -- the Kleaf workspace rs4/build-kernel.sh builds in (and rs4/setup-modules-ws.sh takes its
# prebuilts/external from): AOSP's kernel manifest (common-android16-6.12-lts), every project pinned by
# rs4/kleaf-workspace.xml to the revision of the verified build of 2026-12-07, WITHOUT `common`: this tree is linked
# in as `common` instead. About 27 GB.
#
#   rs4/fetch-workspace.sh --ws <dir> [--jobs N]
set -euo pipefail
SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
die() { echo "ERROR: $*" >&2; exit 1; }
WS=""; JOBS=8
while [[ $# -gt 0 ]]; do case "$1" in --ws) WS="$2"; shift ;; --jobs) JOBS="$2"; shift ;; *) die "unknown: $1" ;; esac; shift; done
[[ -n "$WS" ]] || die "usage: rs4/fetch-workspace.sh --ws <dir> [--jobs N]"
command -v repo >/dev/null || die "repo (https://gerrit.googlesource.com/git-repo) is required"
PIN="$SRC/rs4/kleaf-workspace.xml"; [[ -f "$PIN" ]] || die "no $PIN"
mkdir -p "$WS"; WS="$(readlink -f "$WS")"; cd "$WS"
[[ -d .repo/manifests ]] || repo init -q --repo-url https://gerrit.googlesource.com/git-repo \
  --repo-rev refs/tags/v2.75 -u https://android.googlesource.com/kernel/manifest \
  -b cd0692ac8a092d3fc2f6b58fab6b3d5d9a2f8cd8 --depth=1
[[ "$(git -C .repo/repo rev-parse HEAD)" == 16f1a021f00cb62b8cc8b46e60b4a62060a37dac ]] || \
  die "unexpected git-repo revision; use a fresh --ws directory"
# A slow link is not a dead one: git's own 1000 B/s for 60 s abort killed multi-GB clang fetches before.
export GIT_HTTP_LOW_SPEED_LIMIT=1 GIT_HTTP_LOW_SPEED_TIME=600
cp "$PIN" .repo/manifests/x6833b-kleaf.xml
repo sync -c --no-tags --optimized-fetch --retry-fetches=5 -j"$JOBS" -m x6833b-kleaf.xml
[[ -e common ]] || ln -s "$SRC" common
[[ "$(readlink -f common)" == "$SRC" ]] || die "$WS/common exists and is not this tree"
[[ -e .bazelignore || -L .bazelignore ]] || touch .bazelignore
[[ -x tools/bazel ]] || die "no tools/bazel after the sync (manifest linkfiles missing)"
bad=0
while read -r path rev; do
  got="$(git -C "$path" rev-parse HEAD 2>/dev/null || echo missing)"
  [[ "$got" == "$rev" ]] || { echo "   $path: $got, pinned $rev"; bad=$((bad+1)); }
done < <(grep -oE 'path="[^"]+" revision="[0-9a-f]{40}"' "$PIN" | sed -E 's/path="([^"]+)" revision="([0-9a-f]+)"/\1 \2/')
[[ $bad -eq 0 ]] || die "$bad project(s) not at the pinned revision"
echo "== workspace ready: $WS ($(grep -c '<project' "$PIN") projects at their pins, common -> $SRC)"
