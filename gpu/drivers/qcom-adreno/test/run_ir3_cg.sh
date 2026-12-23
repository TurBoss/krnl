#!/bin/sh
# Builds and runs the host test of the Adreno ir3 code generator: run_ir3_cg.sh [seed]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
mkdir -p objs/ir3-cg-test
. scripts/host-objs.sh
. scripts/host-rivr.sh
# no contraction: the emulator rounds every float operation as the hardware does
export IR3_FLAGS="-std=c++20 -O2 -g -Wall -Wextra -Werror -ffp-contract=off -fno-rtti -fsanitize=address,undefined -fno-sanitize-recover=undefined -Iinclude -Iuser -Igpu -I. -isystem rivr -isystem rivr/comp"
d=gpu/drivers/qcom-adreno
srcs="gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc $(ls gpu/core/shader/glsl/*.cc | tr '\n' ' ')
      $d/ir3_isa.cc $d/ir3_cg.cc $d/ir3_ra.cc $d/ir3_emit.cc $d/cs.cc $d/test/ir3_emu.cc $d/test/ir3_cg_test.cc"
objs=""
for f in $srcs; do objs="$objs objs/ir3-cg-test/$(echo "$f" | tr / _).o"; done
for f in $srcs; do host_stale objs/ir3-cg-test/$(echo "$f" | tr / _).o && echo "$f"; done | xargs -r -P "${JOBS:-6}" -I{} sh -c '
    ${CXX:-g++} $IR3_FLAGS -MD -c "{}" -o objs/ir3-cg-test/$(echo "{}" | tr / _).o' || exit 1
bin=objs/ir3-cg-test/ir3_cg_test
rm -f $bin
${CXX:-g++} -fsanitize=address,undefined $objs rivr/build/librivr.a -lpthread -o $bin || exit 1
ASAN_OPTIONS="detect_leaks=0 ${ASAN_OPTIONS}" exec $bin "$@" # rivr targets and the glsl prelude cache live as long as the process
