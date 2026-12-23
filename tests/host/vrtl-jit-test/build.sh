#!/bin/sh
# Builds the test of vrtl's JIT from the tree it sits in -> objs/host/bin/vrtl_jit_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
#
# M32=1: for the i386 code generator, vrtl_jit_test32
cd "$(dirname "$0")/../../.." || exit 1
mkdir -p objs/host/bin
if [ -n "$M32" ]; then
    LIB=objs/host/rivr32/librivr.a FLAGS=-m32 OUT=objs/host/bin/vrtl_jit_test32
    make -s -C rivr -j4 BUILD=../objs/host/rivr32 CXX="clang++ -m32" ../objs/host/rivr32/librivr.a || exit 1
else
    . scripts/host-rivr.sh
    LIB=rivr/build/librivr.a FLAGS= OUT=objs/host/bin/vrtl_jit_test
fi
# The C library's headers are the host's here.
INC=objs/host/vrtl-include
mkdir -p $INC/libc/sys
for h in $(sed -n 's,^#include "libc/\(.*\)"$,\1,p' user/vrtl/*.cc user/vrtl/*.h | sort -u); do echo "#include <$h>" > $INC/libc/$h; done
for f in interp interp_memory jit jit_calls jit_flags jit_insns jit_lower jit_memory x86_decode machine machine_run acpi cpu cpuid lapic ioapic kvm_clock sync clock console pci pic pit ps2 rtc uart vga vga_modes vga_planes; do
    SRC="$SRC user/vrtl/$f.cc"
done
rm -f $OUT
exec clang++ $FLAGS -std=c++20 -O1 -g -Wall -Wextra -I$INC -Iinclude -Iuser -isystem rivr -isystem rivr/comp \
    tests/host/vrtl-jit-test/jit_test.cc tests/host/shader-test/host_usr.cc $SRC -Wl,--gc-sections -ffunction-sections -no-pie $LIB -lpthread -o $OUT
