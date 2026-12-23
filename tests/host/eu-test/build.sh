#!/bin/sh
# Builds the intel-xe EU encoder / SWSB host test against Mesa 21.3.9 (objs/mesa-brw from mesa/build.sh)
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=$ROOT/objs/host/eu-test
M=${MESA:-/home/ai/src/mesa-remeber/mesa}
B=${MESA_BUILD:-$M/objs/build-i965-x86-64}
[ -f "$ROOT/objs/mesa-brw/libbrwcheck.a" ] || sh "$HERE/mesa/build.sh"
mkdir -p "$OUT"
MINC="-I$HERE/mesa -I$M/include -I$M/src -I$B/src -I$M/src/intel -I$M/src/intel/compiler -I$M/src/compiler
 -I$B/src/compiler -I$M/src/compiler/nir -I$B/src/compiler/nir -I$M/src/util -I$M/src/mesa -I$M/src/mapi
 -I$M/src/gallium/include"
clang++ -std=c++14 -O1 -g -w -DNDEBUG -D_GNU_SOURCE -DHAVE_PTHREAD -DHAVE_ENDIAN_H -DHAVE_TIMESPEC_GET $MINC -c "$HERE/mesa_ref.cc" \
  -o "$OUT/mesa_ref.o"
D=$ROOT/gpu/drivers/intel-xe/eu
clang++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=undefined,bounds -fsanitize-trap=all -I"$ROOT/include" \
  -I"$ROOT/user" -I"$ROOT/gpu" -I"$HERE" "$HERE/eu_test.cc" "$D/gen.cc" "$D/encode.cc" "$D/flow.cc" "$D/swsb.cc" \
  "$ROOT/tests/host/xe-test/host_usr.cc" "$OUT/mesa_ref.o" "$ROOT/objs/mesa-brw/libbrwcheck.a" -lpthread -lm \
  -o "$OUT/eu_test"
echo "built $OUT/eu_test"
