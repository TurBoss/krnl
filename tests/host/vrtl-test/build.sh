#!/bin/sh
# Builds the tests of vrtl from the tree they sit in -> objs/host/bin/vrtl_jit_test, vrtl_video_test
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
#
# M32=1: for the i386 code generator, with 32 at the end of the names
cd "$(dirname "$0")/../../.." || exit 1
mkdir -p objs/host/bin
if [ -n "$M32" ]; then
    LIB=objs/host/rivr32/librivr.a FLAGS=-m32 BITS=32
    make -s -C rivr -j4 BUILD=../objs/host/rivr32 CXX="clang++ -m32" ../objs/host/rivr32/librivr.a || exit 1
else
    . scripts/host-rivr.sh
    LIB=rivr/build/librivr.a FLAGS= BITS=
fi
# The C library's headers are the host's here.
INC=objs/host/vrtl-include
mkdir -p $INC/libc/sys
for h in $(sed -n 's,^#include "libc/\(.*\)"$,\1,p' user/vrtl/*.cc user/vrtl/*.h | sort -u); do echo "#include <$h>" > $INC/libc/$h; done
for f in interp interp_memory interp_x87 jit jit_calls jit_flags jit_insns jit_lower jit_memory x86_decode machine machine_run acpi cpu cpuid lapic ioapic kvm_clock sync clock tsc console pci pic pit ps2 rtc uart \
         dma sb16 opl midi sound_out sound_in mouse \
         vbe vga vga_modes vga_planes vga_render vga_text bios bios_disk bios_fonts bios_graphics bios_keyboard bios_vbe bios_video; do
    SRC="$SRC user/vrtl/$f.cc"
done
for t in jit video; do
    OUT=objs/host/bin/vrtl_${t}_test$BITS
    rm -f $OUT
    clang++ $FLAGS -std=c++20 -O1 -g -Wall -Wextra -I$INC -Iinclude -Iuser -isystem rivr -isystem rivr/comp tests/host/vrtl-test/${t}_test.cc \
        tests/host/vrtl-test/host_vm.cc tests/host/shader-test/host_usr.cc $SRC -Wl,--gc-sections -ffunction-sections -no-pie $LIB -lpthread -o $OUT &
done
for job in $(jobs -p); do wait $job || exit 1; done
