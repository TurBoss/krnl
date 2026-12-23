#!/bin/sh
# Build and run the R600/R700 shader core model unit tests
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
dir=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$dir/../../../.." && pwd)
out="$top/objs/sq-test"
mkdir -p "$out"
nice g++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I"$dir" -I"$top/include" -o "$out/sq_test" "$dir/sq_test.cc"
exec "$out/sq_test"
