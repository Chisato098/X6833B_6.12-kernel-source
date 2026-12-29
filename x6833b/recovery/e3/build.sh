#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Experimental helpers only. Does not create a flashable E3 image.
set -eu
here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
out=${1:?new output directory required}
test ! -e "$out"
cc=${ANDROID_NDK_HOME:?}/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android31-clang
mkdir -p "$out"
for name in fox-menu fox-mountns; do
    source="$here/$name.c"
    if [ "$name" = fox-menu ]; then source="$here/../fox-menu.c"; fi
    "$cc" -std=gnu11 -Os -static -ffunction-sections -fdata-sections -D_FORTIFY_SOURCE=2 \
        -DFOX_E3_STANDARD_PATHS=1 -Wall -Wextra -Werror -Wformat=2 \
        -Wl,--gc-sections,-z,noexecstack,--build-id=sha1 -s "$source" -o "$out/$name"
done
