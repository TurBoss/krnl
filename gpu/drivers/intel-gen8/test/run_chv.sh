#!/bin/sh
# Builds and runs the host test of the CHV/BSW display: run_chv.sh; CHV_LOG=1 shows the driver's log
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
D=gpu/drivers/intel-gen8 T=$D/test O=objs/chv-test
mkdir -p $O
${CXX:-g++} -std=c++20 -O1 -g -Wall -Wextra -Wno-missing-field-initializers -Wno-extra -DINTEL_GEN8 -I$T/shadow -Iinclude -Iuser -Igpu -Ii2c -I. \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    $D/uncore.cc $D/gtt.cc $D/ppgtt.cc $D/lrc.cc $D/engine.cc $D/display.cc $D/display_ddi.cc $D/display_skl.cc $D/display_icl.cc $D/display_chv.cc $D/dpio_chv.cc $D/pll.cc \
    gpu/drivers/intel-common/io.cc gpu/drivers/common/mode.cc gpu/core/pipe.cc $T/chv_display_test.cc -o $O/test || exit 1
# The test never frees its devices
ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0} exec $O/test
