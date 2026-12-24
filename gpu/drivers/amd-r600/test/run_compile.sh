#!/bin/sh
# Builds and runs the shader-level test of the R600/R700 compiler against the IR reference: run_compile.sh
# RIVR=<dir> takes another rivr checkout for the reference JIT
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/compile-test
mkdir -p $out
rivr=${RIVR:-rivr}
if [ "$rivr" = rivr ]; then
    nice -n 10 sh scripts/host-rivr.sh || exit 1
else
    nice -n 10 make -s -C "$rivr" -j4 build/librivr.a || exit 1
fi
flags="-std=c++20 -O1 -g -Wall -Wextra -fno-rtti -Igpu/drivers/amd-r600/test -Iinclude -Iuser -Igpu -I. -isystem $rivr -isystem $rivr/comp -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
srcs="gpu/core/shader/ir.cc gpu/core/shader/interp.cc gpu/core/shader/jit.cc gpu/core/shader/spirv.cc $(echo gpu/core/shader/glsl/*.cc)
      gpu/drivers/amd-r600/compile.cc gpu/drivers/amd-r600/test/compile_test.cc"
# Header dependencies with -MD (not -MMD: rivr comes in through -isystem), at most 4 compiles at a time
mk=$out/Makefile
objs=""
{
    for f in $srcs; do
        o=$out/$(echo "$f" | tr / _).o
        objs="$objs $o"
        printf '%s: %s %s\n\t%s %s -MD -MP -c %s -o %s\n' "$o" "$f" "$mk" "${CXX:-g++}" "$flags" "$f" "$o"
    done
    printf '%s/compile_test:%s %s/build/librivr.a\n\t%s -fsanitize=address,undefined %s %s/build/librivr.a -lpthread -o $@\n' \
        "$out" "$objs" "$rivr" "${CXX:-g++}" "$objs" "$rivr"
    printf -- '-include %s/*.d\n' "$out"
} > $mk.new
cmp -s $mk.new $mk && rm $mk.new || mv $mk.new $mk
nice -n 10 make -s -j4 -f $mk $out/compile_test || exit 1
# Kept on purpose or not freed outside of this test: the rivr x86-64 target of each JIT compile (rivr
# codegen/x86/emit.cc targetX86_64) and the GLSL frontend's tables allocated outside of a session (session.h outside)
printf 'leak:targetX86_64\nleak:prelude_put\nleak:pp_put\n' > $out/lsan.supp
LSAN_OPTIONS=suppressions=$out/lsan.supp exec $out/compile_test "$@"
