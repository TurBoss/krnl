#!/bin/sh
# Builds and runs the host test of the R300 to R500 vertex shader compiler against the PVS model, then the mutation
# check: run_pvs.sh [-v] [-t name] [-n rounds] [seed]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/amd-r300-pvs
d=gpu/drivers/amd-r300
pvs="$d/r300_pvs.cc gpu/core/shader/webs.cc"
mkdir -p $out/tmp || exit 1
export TMPDIR=$PWD/$out/tmp
freestanding="-std=c++20 -ffreestanding -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -Wall -Wextra -Werror -Iinclude -Iuser -Igpu"
for f in $pvs; do
    ${CXX:-g++} $freestanding -nostdinc++ -O2 -c $f -o $out/$(basename $f .cc)_freestanding.o || exit 1
done
. scripts/host-objs.sh
. scripts/host-rivr.sh
export PVS_FLAGS="-std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-missing-field-initializers -ffp-contract=off -fsanitize=address,undefined -fno-sanitize=vptr -fno-sanitize-recover=undefined -Iinclude -Iuser -Igpu -I. -isystem rivr -isystem rivr/comp"
common="gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc gpu/core/shader/webs.cc $(ls gpu/core/shader/glsl/*.cc | tr '\n' ' ')"
srcs="$common $d/test/pvs_test.cc"
obj() { echo "$out/$(echo "$1" | tr / _).o"; }
for f in $srcs; do host_stale "$(obj "$f")" && echo "$f"; done | xargs -r -P "${JOBS:-4}" -I{} sh -c '
    ${CXX:-g++} $PVS_FLAGS -MD -c "{}" -o '"$out"'/$(echo "{}" | tr / _).o' || exit 1
objs=""
for f in $srcs; do objs="$objs $(obj "$f")"; done
# the compiler as is, and with one encoding broken on purpose (R300_PVS_MUTATE in r300_pvs.cc)
for k in 0 1 2 3 4; do
    o=$out/r300_pvs_m$k.o
    if [ ! -e $o ] || [ $d/r300_pvs.cc -nt $o ] || [ $d/r300_pvs.h -nt $o ] || [ gpu/core/shader/webs.h -nt $o ]; then
        ${CXX:-g++} $PVS_FLAGS -DR300_PVS_MUTATE=$k -c $d/r300_pvs.cc -o $o || exit 1
    fi
    rm -f $out/pvs_test_m$k
    ${CXX:-g++} -fsanitize=address,undefined $objs $o rivr/build/librivr.a -lpthread -o $out/pvs_test_m$k || exit 1
done
# rivr targets and the glsl prelude cache live as long as the process
export ASAN_OPTIONS="detect_leaks=0 ${ASAN_OPTIONS}"
$out/pvs_test_m0 "$@" || exit 1
for k in 1 2 3 4; do
    if $out/pvs_test_m$k -n 20 >$out/mutation_$k.log 2>&1; then
        echo "mutation $k: not detected"
        exit 1
    fi
    echo "mutation $k: detected ($(grep -c '^FAIL' $out/mutation_$k.log) reported failures)"
done
rm -f $out/mutation_*.log
