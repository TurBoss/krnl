#!/bin/sh
# Builds Mesa's Intel gen and elk compiler libraries of a current Mesa tree (MESA27) into objs/mesa27
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
M=${MESA27:-$HOME/src/mesa}
B=$ROOT/objs/mesa27
[ -f "$B/build.ninja" ] || meson setup "$B" "$M" -Dbuildtype=release -Dgallium-drivers= -Dvulkan-drivers= -Dopengl=false \
  -Dgles1=disabled -Dgles2=disabled -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dplatforms= -Dtools=intel -Dllvm=disabled \
  -Dvideo-codecs= -Db_ndebug=false -Dintel-elk=true
ninja -C "$B" src/intel/compiler/gen/libintel_compiler_gen.a src/intel/compiler/elk/libintel_compiler_elk.a \
  src/intel/dev/libintel_dev.a src/util/libmesa_util.a src/util/libmesa_util_simd.a src/util/blake3/libblake3.a \
  src/c11/impl/libmesa_util_c11.a src/util/libxmlconfig.a
clang++ -std=c++20 -O1 -c "$HERE/nir_stub.cc" -o "$B/nir_stub.o"
echo "built $B"
