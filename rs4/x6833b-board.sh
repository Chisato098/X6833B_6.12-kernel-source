#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Export source files for the X6833B DDK labels. Never import development .ko files.
set -euo pipefail
src=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
ws=$(realpath -e -- "${1:?usage: x6833b-board.sh MODULE_WORKSPACE}")
rev=$(cat "$src/x6833b/board-modules.rev")
[[ $rev =~ ^[0-9a-f]{40}$ && -d $ws/kernel ]] || { echo 'Invalid workspace or board revision' >&2; exit 1; }
repo=${X6833B_MODULES_SOURCE:-$ws/x6833b-board.git}
if [[ -z ${X6833B_MODULES_SOURCE:-} ]]; then
    if [[ ! -d $repo ]]; then git init -q --bare "$repo"; fi
    if ! git -C "$repo" cat-file -e "$rev^{commit}" 2>/dev/null; then
        git -C "$repo" fetch --no-tags --depth=1 \
            https://github.com/Chisato098/X6833B_6.12-kernel-modules.git "$rev"
    fi
fi
[[ $(git -C "$repo" rev-parse --verify "$rev^{commit}") == "$rev" ]]
dest="$ws/x6833b-board-$rev"
if [[ ! -d $dest ]]; then
    stage=$(mktemp -d "$ws/.x6833b-board.XXXXXXXX")
    trap 'rm -rf -- "$stage"' EXIT
    git -C "$repo" archive "$rev" -- display/x6833b flashlight/flashlights-aw36515 nfc/pn553 \
        touchscreen/x6833b tests/test_x6833b_touch.c | tar -xf - -C "$stage"
    test -s "$stage/touchscreen/x6833b/BUILD.bazel"
    test -s "$stage/tests/test_x6833b_touch.c"
    test -s "$stage/display/x6833b/BUILD.bazel"
    test -s "$stage/flashlight/flashlights-aw36515/BUILD.bazel"
    test -s "$stage/nfc/pn553/BUILD.bazel"
    [[ -z $(find "$stage" -name '*.ko' -print -quit) ]]
    mv "$stage" "$dest"
fi
ln -sfn "$dest" "$ws/kernel/x6833b-board"
echo "X6833B board DDK sources: $rev"
