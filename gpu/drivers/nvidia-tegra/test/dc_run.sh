#!/bin/sh
# Builds and runs the host test of the Tegra display driver (DC, HDMI, DDC, PLL_D) against its register model
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/nvidia-tegra-dc
src=gpu/drivers/nvidia-tegra
drv="$src/soc.cc $src/dc.cc $src/hdmi.cc $src/ddc.cc $src/disp_clk.cc"
mkdir -p $out/tmp || exit 1
export TMPDIR=$PWD/$out/tmp
freestanding="-std=c++20 -ffreestanding -fno-exceptions -fno-rtti -Wall -Wextra -Werror -nostdinc++ -Iinclude -Iuser -Igpu -Ii2c"
# Same target flags as USER_CXXFLAGS for ARCH=arm
if command -v clang++ >/dev/null 2>&1; then
    for f in $drv; do
        clang++ --target=arm-unknown-none-eabi -march=armv6k -marm -mfpu=vfp -mfloat-abi=softfp -mtp=cp15 -fno-pic \
            -fno-pie -O2 -fno-threadsafe-statics -fno-use-cxa-atexit $freestanding \
            -c $f -o $out/$(basename $f .cc)_arm.o || exit 1
    done
fi
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Iinclude -Iuser -Igpu -Ii2c -I. $drv $src/test/dc_test.cc gpu/drivers/common/mode.cc i2c/core/core.cc \
    -o $out/dc_test || exit 1
exec $out/dc_test "$@"
