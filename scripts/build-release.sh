#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
case "$1" in
    portable) flags='-O2 -march=x86-64 -mtune=generic';;
    aggressive) flags='-O3 -march=native -flto';;
    *) exit 2;;
esac
test "$(git hash-object Libraries/include/infiltratr/filesystem_module_v2.h)" = 2ef886bebb4e4e62290b1285fab630d4ec695f99
test "$(git hash-object Libraries/include/infiltratr/filesystem_format_choices_v2.h)" = c95fbc8f0a49595a0a8a071ab252e61857bb9e1b
make clean
make CFLAGS="$flags" check
sh scripts/package.sh "$2"
