#!/bin/sh
# Builds and runs the host test of the V3D control list encoder and decoder: run_cl.sh [-v] [random cases]
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/bcm-v3d-cl
src=gpu/drivers/bcm-v3d
mesa=${MESA_DIR:-$HOME/src/mesa}
mkdir -p $out
freestanding="-std=c++20 -ffreestanding -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Iinclude -Iuser -Igpu"
${CXX:-g++} $freestanding -c $src/cl_decode.cc -o $out/cl_decode_freestanding.o || exit 1
if command -v clang++ >/dev/null 2>&1; then
    # Same flags as USER_CXXFLAGS for ARCH=aarch64
    clang++ --target=aarch64-unknown-none-elf -mcpu=cortex-a57 -nostdinc++ -fno-pic -fno-pie -O2 \
        -fno-threadsafe-statics -fno-use-cxa-atexit -fno-c++-static-destructors $freestanding \
        -c $src/cl_decode.cc -o $out/cl_decode_aarch64.o || exit 1
else
    echo "clang++ not found: aarch64 freestanding build skipped"
fi
# Mesa's own generator writes its pack headers for the byte comparison; they stay in objs/cl-mesa
mesa_flags=
gen=$mesa/src/broadcom/cle/gen_pack_header.py
if [ -f "$gen" ] && command -v python3 >/dev/null 2>&1; then
    mkdir -p objs/cl-mesa
    for v in 42 71; do
        python3 "$gen" "$mesa/src/broadcom/cle/v3d_packet.xml" $v > objs/cl-mesa/v3d_packet_v${v}_pack.h || exit 1
    done
    mesa_flags="-DCL_MESA_CHECK -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0 -isystem objs/cl-mesa
        -isystem $mesa/src -isystem $mesa/include -isystem $mesa/src/broadcom"
else
    echo "Mesa sources or python3 not found: Mesa comparison skipped"
fi
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu $mesa_flags $src/cl_decode.cc $src/test/cl_test.cc -o $out/cl_test || exit 1
MESA_DIR=$mesa exec $out/cl_test "$@"
