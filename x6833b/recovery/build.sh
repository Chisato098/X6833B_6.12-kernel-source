#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu
here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
out=${1:?usage: set ANDROID_NDK_HOME and pass an output directory}
cc=${ANDROID_NDK_HOME:?}/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android31-clang
mkdir -p "$out"
for name in fox-lp fox-view fox-menu; do
    "$cc" -std=gnu11 -Os -static -ffunction-sections -fdata-sections -D_FORTIFY_SOURCE=2 \
        -Wall -Wextra -Werror -Wformat=2 -Wl,--gc-sections,-z,noexecstack,--build-id=sha1 \
        -s "$here/$name.c" -o "$out/$name"
done
